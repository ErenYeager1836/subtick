// Soak test: 2000 reliable messages through a lossy, duplicating, reordering link.
// Every message must arrive exactly once and no packet may exceed MAX_PACKET_SIZE.
#include "subtick/network_simulator.hpp"
#include "subtick/packet.hpp"
#include "subtick/reliability.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>

#define TEST_ASSERT(expr) do { if (!(expr)) { std::cerr << "Assertion failed: " #expr " (line " << __LINE__ << ")\n"; std::abort(); } } while (0)

using namespace subtick;

int main() {
    constexpr uint32_t kMessages = 2000;
    NetworkSimulatorConfig link;
    link.packet_loss_rate = 0.20f;
    link.duplicate_rate = 0.10f;
    link.reorder_rate = 0.10f;
    NetworkSimulator a_to_b(link, 7);
    NetworkSimulator b_to_a(link, 11);
    ReliabilitySystem a;
    ReliabilitySystem b;

    for (uint32_t i = 0; i < kMessages; ++i) {
        std::vector<uint8_t> m(4 + i % 60);
        std::memcpy(m.data(), &i, 4);
        a.queue_reliable_message(m);
    }

    std::map<uint32_t, int> seen;
    size_t largest_packet = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (a.pending_reliable_count() > 0) {
        TEST_ASSERT(std::chrono::steady_clock::now() < deadline);

        Packet out;
        out.header = a.prepare_outgoing_header();
        BitWriter w;
        a.pack_reliable_messages(w, out.header.sequence);
        out.payload.assign(w.bytes().begin(), w.bytes().end());
        largest_packet = std::max(largest_packet, out.serialize().size());
        a_to_b.send(out);

        for (auto& p : a_to_b.poll_ready_packets(Clock::now_us() + 2'000)) {
            b.process_incoming_header(p.header);
            BitReader r(p.payload);
            for (auto& msg : b.unpack_reliable_messages(r)) {
                uint32_t id = 0;
                std::memcpy(&id, msg.data(), 4);
                ++seen[id];
            }
            Packet reply;
            reply.header = b.prepare_outgoing_header();
            b_to_a.send(reply);
        }
        for (auto& p : b_to_a.poll_ready_packets(Clock::now_us() + 2'000)) {
            a.process_incoming_header(p.header);
        }
    }

    TEST_ASSERT(seen.size() == kMessages);
    for (const auto& [id, count] : seen) {
        TEST_ASSERT(count == 1);
    }
    TEST_ASSERT(largest_packet <= MAX_PACKET_SIZE);
    std::cout << "[PASS] soak: " << kMessages << " messages delivered exactly once over 20% loss, "
              << "10% duplication, 10% reordering; " << a_to_b.total_sent() << " packets sent, largest "
              << largest_packet << " bytes\n";
    return 0;
}
