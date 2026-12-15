// Regression tests for bugs found while hardening subtick. Each test failed (or
// tripped UBSan) on the code before its fix.
#include "subtick/bitstream.hpp"
#include "subtick/fragmentation.hpp"
#include "subtick/reliability.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

#define TEST_ASSERT(expr) do { if (!(expr)) { std::cerr << "Assertion failed: " #expr " (line " << __LINE__ << ")\n"; std::abort(); } } while (0)

using namespace subtick;

// pack_reliable_messages counted messages against the writer's size before any of
// them was written, so ten 200-byte messages "fitted" in one 1188-byte payload.
static void test_reliable_packing_respects_payload_limit() {
    ReliabilitySystem rs;
    std::vector<uint8_t> msg(200, 0xAB);
    for (int i = 0; i < 10; ++i) rs.queue_reliable_message(msg);

    auto header = rs.prepare_outgoing_header();
    BitWriter writer;
    rs.pack_reliable_messages(writer, header.sequence);

    TEST_ASSERT(writer.byte_size() <= MAX_PAYLOAD_SIZE);

    BitReader reader(writer.bytes());
    ReliabilitySystem receiver;
    auto got = receiver.unpack_reliable_messages(reader);
    TEST_ASSERT(got.size() == 5);  // 2-byte count + 5 * (4 + 2 + 200) = 1032 bytes; a sixth would make 1238
    std::cout << "[PASS] test_reliable_packing_respects_payload_limit\n";
}

// Duplicate suppression used a 256-slot ring keyed by (id & 0xFFFF). Once 256 newer
// messages had been delivered, a late retransmission of an old one was delivered again.
static void test_old_reliable_message_is_not_redelivered() {
    ReliabilitySystem sender;
    ReliabilitySystem receiver;
    std::vector<uint8_t> payload{1, 2, 3};
    for (int i = 0; i < 300; ++i) sender.queue_reliable_message(payload);

    // Capture a packet carrying message 1 (a retransmission that arrives late).
    auto h0 = sender.prepare_outgoing_header();
    BitWriter first;
    sender.pack_reliable_messages(first, h0.sequence);

    size_t delivered = 0;
    {
        BitReader r(first.bytes());
        delivered += receiver.unpack_reliable_messages(r).size();
    }
    // Deliver messages 1..300 in id order by acking and re-packing.
    while (sender.pending_reliable_count() > 0) {
        auto h = sender.prepare_outgoing_header();
        BitWriter w;
        sender.pack_reliable_messages(w, h.sequence);
        BitReader r(w.bytes());
        delivered += receiver.unpack_reliable_messages(r).size();
        PacketHeader ack;
        ack.sequence = 0;
        ack.ack = h.sequence;
        sender.process_incoming_header(ack);
    }
    TEST_ASSERT(delivered == 300);

    BitReader late(first.bytes());
    TEST_ASSERT(receiver.unpack_reliable_messages(late).empty());
    std::cout << "[PASS] test_old_reliable_message_is_not_redelivered\n";
}

// Loss detection looked at exactly one sequence (ack - 33) per received header and
// was disabled while ack < 33. When the peer's ack advanced by more than one between
// our received packets, the sequences it skipped were never counted as lost.
static void test_loss_detection_counts_every_unacked_packet() {
    ReliabilitySystem rs;
    for (int i = 0; i < 200; ++i) rs.prepare_outgoing_header();

    // Peer acks only every 4th packet and reports nothing else.
    for (uint16_t ack = 3; ack < 200; ack += 4) {
        PacketHeader h;
        h.ack = ack;
        rs.process_incoming_header(h);
    }
    // Packets 0..(199-33) are now outside the window; 3 of every 4 were never acked.
    const double lost = static_cast<double>(rs.packet_loss_ratio()) * 200.0;
    TEST_ASSERT(std::lround(lost) == 3 * 42);
    std::cout << "[PASS] test_loss_detection_counts_every_unacked_packet (" << std::lround(lost) << " lost)\n";
}

static void test_loss_detection_survives_sequence_wraparound() {
    // 300 packets acked one by one, then a wrap: sequences 65530..65535, 0..10.
    ReliabilitySystem rs;
    for (int i = 0; i < 65530; ++i) {
        auto h = rs.prepare_outgoing_header();
        PacketHeader ack;
        ack.ack = h.sequence;
        rs.process_incoming_header(ack);
    }
    TEST_ASSERT(rs.packet_loss_ratio() == 0.0f);
    for (int i = 0; i < 6 + 45; ++i) rs.prepare_outgoing_header();  // 65530..65535, 0..44
    // Only 44 is acked. Everything up to 44 - 33 = 11 (8 + 12 packets across the wrap)
    // left the window unacked. The old code skipped detection whenever ack < 33.
    PacketHeader h;
    h.ack = 44;
    rs.process_incoming_header(h);
    const double lost = static_cast<double>(rs.packet_loss_ratio()) * (65530.0 + 51.0);
    TEST_ASSERT(std::lround(lost) == 6 + 12);
    std::cout << "[PASS] test_loss_detection_survives_sequence_wraparound (" << std::lround(lost) << " lost)\n";
}

// static_cast<uint32_t>(NaN) and of 4294967296.0f are undefined behaviour.
static void test_quantize_nan_and_full_width() {
    BitWriter w;
    w.write_quantized_float(std::numeric_limits<float>::quiet_NaN(), -1.0f, 1.0f, 16);
    w.write_quantized_float(1.0f, 0.0f, 1.0f, 32);
    w.write_quantized_float(std::numeric_limits<float>::infinity(), 0.0f, 1.0f, 32);
    BitReader r(w.bytes());
    TEST_ASSERT(r.read_quantized_float(-1.0f, 1.0f, 16) == -1.0f);
    TEST_ASSERT(r.read_quantized_float(0.0f, 1.0f, 32) == 1.0f);
    TEST_ASSERT(r.read_quantized_float(0.0f, 1.0f, 32) == 1.0f);
    TEST_ASSERT(!r.has_overflowed());
    std::cout << "[PASS] test_quantize_nan_and_full_width\n";
}

static std::vector<uint8_t> fragment(uint16_t msg, uint16_t index, uint16_t total, uint32_t size,
                                     std::vector<uint8_t> body) {
    BitWriter w;
    FragmentHeader{msg, index, total, size}.serialize(w);
    w.write_bytes(body);
    return {w.bytes().begin(), w.bytes().end()};
}

// One 11-byte packet claiming 65535 fragments made the reassembler allocate 65535
// chunk slots; one per message id was ~100 GB.
static void test_reassembler_bounds_memory() {
    Reassembler r;
    TEST_ASSERT(!r.ingest_fragment(fragment(1, 0, 65535, 65535u * 1100u, {1})));
    TEST_ASSERT(r.active_assemblies() == 0);

    for (uint16_t id = 0; id < 1000; ++id) {
        r.ingest_fragment(fragment(id, 0, 2, 2200, std::vector<uint8_t>(1100, 7)));
    }
    TEST_ASSERT(r.active_assemblies() <= Reassembler::MAX_CONCURRENT_ASSEMBLIES);
    std::cout << "[PASS] test_reassembler_bounds_memory\n";
}

// The assembled payload's length was never compared with total_size.
static void test_reassembler_rejects_size_mismatch() {
    Reassembler r;
    TEST_ASSERT(!r.ingest_fragment(fragment(9, 0, 2, 20, std::vector<uint8_t>(10, 1))));
    auto out = r.ingest_fragment(fragment(9, 1, 2, 20, std::vector<uint8_t>(500, 2)));
    TEST_ASSERT(!out.has_value());

    Fragmenter f;
    std::vector<uint8_t> payload(3000);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i * 7);
    std::optional<std::vector<uint8_t>> done;
    for (auto& frag : f.split(payload, 42)) done = r.ingest_fragment(frag);
    TEST_ASSERT(done && *done == payload);
    std::cout << "[PASS] test_reassembler_rejects_size_mismatch\n";
}

int main() {
    test_reliable_packing_respects_payload_limit();
    test_old_reliable_message_is_not_redelivered();
    test_loss_detection_counts_every_unacked_packet();
    test_loss_detection_survives_sequence_wraparound();
    test_quantize_nan_and_full_width();
    test_reassembler_bounds_memory();
    test_reassembler_rejects_size_mismatch();
    std::cout << "All regression tests passed.\n";
    return 0;
}
