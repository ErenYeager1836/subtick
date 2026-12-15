# subtick design

subtick is a header-only C++20 library of the pieces a client/server action game
needs on top of UDP. It does not open sockets: the application moves bytes, and the
tests move them through `NetworkSimulator`.

## Packet header and acks

Every packet starts with 12 bytes: protocol id (4), sequence (2), ack (2) and an
ack bitfield (4). `ack` is the newest sequence received from the peer and bit `i` of
the bitfield says whether `ack - 1 - i` was received too, so one packet acknowledges
up to 33 packets. Acks are therefore redundant by construction: a packet is only
unacknowledged if it was lost or if every one of the next ~32 return packets was.
This is the scheme from Glenn Fiedler's "Reliability over UDP".

Sequence numbers are 16 bits and wrap. All comparisons go through
`sequence_greater_than`, which treats the half of the space ahead of a number as
"newer".

## Sent packet records and loss

`SentPacketRecord`s live in a 256-slot `SequenceBuffer` indexed by `sequence % 256`.
A record leaves the buffer in one of three ways:

1. **Acked**: marked `acknowledged`; RTT is sampled (RFC 6298 smoothing).
2. **Out of the ack window**: once the peer's ack is more than 32 past it, no future
   bitfield can mention it, so it is counted as lost.
3. **Evicted**: if a record is still unacked when its slot is reused 256 sequences
   later, it is counted as lost at that point.

Before v1.1 only one sequence (`ack - 33`) was checked per received header, and the
check was skipped while `ack < 33`. When the peer's ack jumped by more than one between
our received packets (any loss on the return path), the skipped sequences were never
examined, and after every wrap of the 16-bit counter loss detection stopped for 33
packets. `packet_loss_ratio()` under-reported accordingly. The detector now walks
every sequence from the last checked one up to `ack - 33`.

## Reliable messages

`queue_reliable_message` appends to a pending queue. Each outgoing packet carries as
many pending messages as fit (`count:u16`, then `id:u32 size:u16 bytes` each) and
records their ids against the packet's sequence. When that packet is acked, those
messages leave the queue. Until then they are re-sent in every packet, which costs
bandwidth but needs no resend timer and recovers from loss in one packet interval.

Fixed in v1.1:

- **Packet size.** The fit check compared each message with the writer's size
  *before* anything was written, so every message passed and packets grew past the
  1,200-byte limit. The check now accumulates.
- **Exactly-once delivery.** Duplicates were filtered through a 256-slot ring keyed by
  `id & 0xFFFF`. After 256 newer messages, a late retransmission of an old one found
  its slot overwritten and was delivered again. The receiver now keeps a floor (every
  id below it was delivered) and a set of ids delivered above the floor. The set only
  holds the reordering gap and is capped at 65,536 entries; a message refused because
  of the cap is simply re-sent.

Delivery is not ordered. Ordered channels would sit on top of this.

## Fragmentation

`Fragmenter` splits a payload into chunks of at most 1,100 bytes, each prefixed by
`message_id:u16 index:u16 total:u16 size:u32`. `Reassembler` collects them per
`message_id` and expires partial messages after 5 s.

The fragment header is attacker-controlled, so the receiver bounds what it trusts:

| Limit | Why |
| --- | --- |
| `total_fragments <= 256` | one 11-byte packet claiming 65,535 fragments allocated 65,535 chunk slots (~1.5 MB); one per message id was ~100 GB |
| at most 64 assemblies in progress | same attack spread over message ids |
| bytes received <= `total_size`, and equal on completion | the assembled length was never compared with the header |
| a header that disagrees with the assembly in progress is dropped | fixed in v1.0.1 (heap overflow) |

## Quantization

`write_quantized_float(v, min, max, bits)` maps `v` onto `[0, 2^bits - 1]`. It now
scales in double: in float, `0xFFFFFFFF` rounds to `2^32` and the cast back to
`uint32_t` was undefined behaviour, which corrupted every 32-bit field written at
`max`. NaN encodes as `min` (casting NaN to an integer is also undefined) and
infinities clamp. CI's sanitizer job enables `-fsanitize=float-cast-overflow`, which
GCC leaves out of `-fsanitize=undefined`.

## Lag compensation and prediction

`LagCompensator` keeps per-entity hitbox histories and answers "where was this box at
tick + fraction" by linear interpolation, then ray-casts with the slab method.
`ClientPredictor` keeps up to 256 predicted inputs and, when an authoritative state
differs by more than a threshold, snaps to it and replays the unacknowledged inputs.

## Not implemented

- Connection handshake, authentication, encryption. Anyone who can send to the port
  can inject packets; the protocol id is a filter, not a secret.
- Congestion control beyond the token bucket.
- Ordered reliable channels.
