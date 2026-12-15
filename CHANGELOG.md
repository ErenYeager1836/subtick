# Changelog

## 1.1.0 (unreleased)

### Fixed
- `pack_reliable_messages` let packets grow past `MAX_PAYLOAD_SIZE`: the fit check did
  not add up the messages already chosen.
- Reliable messages could be delivered twice: duplicate filtering used a 256-slot ring
  keyed by `id & 0xFFFF`, so a late retransmission of a message older than 256 newer
  ones was accepted again.
- Packet loss was under-counted: only `ack - 33` was checked per received header,
  never while `ack < 33` (so after every sequence wrap), and unacked packets evicted
  from the sent buffer were dropped silently.
- `write_quantized_float` had undefined behaviour for NaN and for `max` at 32 bits
  (the value read back was 0 instead of `max`).
- `Reassembler` could be made to allocate ~1.5 MB per 11-byte fragment and did not
  check the assembled size against the header. It now caps fragments per message
  (256) and concurrent assemblies (64), and enforces `total_size`.
- `Fragmenter(0)` divided by zero.

### Added
- Soak test (2,000 reliable messages over 20% loss, 10% duplication, 10% reordering).
- CI on macOS and Linux/Clang; `float-cast-overflow` in the sanitizer job.
- `docs/DESIGN.md`.

## 1.0.1
- Fixed a heap-buffer-overflow in `Reassembler` on inconsistent fragment headers.

## 1.0.0
- Initial release.
