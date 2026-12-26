# Reticulum for Gyr

Use one datagram at a time, over any interface you control. The package
targets [Python RNS 1.6.2](https://pypi.org/project/rns/1.6.2/). It has
no runtime dependency on Python, a Reticulum daemon, a socket library or
a particular radio. There is no global routing table or background task.

Run `gyr lib add reticulum` or add the dependency directly. The host
endpoint uses Gyr's X25519 and Ed25519 implementations from `std.tls`.
Enable the feature in your project's `gyr.toml` for that API.

```toml
[deps]
reticulum = { lib = "reticulum" }

[std]
features = { net = ["tls"] }
```

For just `reticulum.packet` or `reticulum.framing`, the dependency alone
is enough. See [the device smoke test](tests/core.gyr).

For a working example, see the [Gyr endpoint](../../test/reticulum/live/src/main.gyr)
and its [Python peer](../../test/reticulum/live.py). They exchange datagrams
through an HDLC pipe. The test uses public fixture keys and short deadlines.
Generate your own keys and choose timeouts for your interface.

On [WebAssembly](../../docs/wasm.md), supply the transport from the embedder. Configuration parsing and the protocol work without sockets. The socket adapters are available when `interfaces.SOCKETS` is true. Saving private state requires a host with explicit file permission support.

## Start with the layer you need

- For a complete routing loop, follow [Running a transport node](NODE.md).
  The core calls are `receive`, `tick`, `next_transmission` and `next_event`.
- For a TCP or UDP application, see [Host integration](HOST.md). It covers
  connecting to a shared Python instance, simultaneous links, storage and
  remote management.
- For automatic transfer retries and rate adaptation, start with the
  [resource scheduler](TRANSFERS.md).
- To publish or find interfaces, see [Interface discovery](DISCOVERY.md).

## Pick an entry point

| Import | What goes in and comes out |
| --- | --- |
| [reticulum](src/reticulum.gyr) | Complete datagrams for endpoints, including encrypted delivery, receipts and the [link handshake](src/connection.host.gyr) |
| [reticulum.node](NODE.md) | Queues, interface policies, discovery, forwarding, announce retries, tunnel recovery and proof cache |
| [reticulum.sessions](src/sessions/sessions.host.gyr) | Concurrent link handshakes, interface binding, keepalives, identification and teardown |
| [reticulum.interfaces](src/interfaces/interfaces.host.gyr) | TCP, UDP, shared RNS data port, configuration and approved automatic connections |
| [reticulum.discovery](DISCOVERY.md) | Signed public and encrypted interface advertisements, peer selection and monitoring |
| [reticulum.storage](src/storage/storage.host.gyr) | Private identity files, signed route snapshots and publishing with automatic ratchet rotation |
| [reticulum.ratchet](src/ratchet/ratchet.host.gyr) | Signed Python-compatible private ratchet files and key retention |
| [reticulum.management](src/management/rpc.gyr) | Status, path tables, announcement rates, blackhole lists and update schedules |
| [reticulum.packet](src/packet/packet.gyr) | Header 1 or 2, flags, addresses, context, payload view and route-independent packet hash |
| [reticulum.framing](src/framing/framing.gyr) | Incremental HDLC or KISS data frames on byte streams |
| [reticulum.ifac](src/ifac/ifac.gyr) | Optional interface access code and masking around a datagram |
| [reticulum.identity](src/identity/identity.gyr) | Key bytes, names, addresses, SINGLE encryption, ratchets, signatures, proofs and [announce payloads](src/identity/announce.gyr) |
| [reticulum.token](src/token/token.gyr) | AES-CBC and HMAC-SHA256 tokens with 32- or 64-byte keys |
| [reticulum.bzip2](src/bzip2/decode.gyr) | Pure Gyr bzip2 [compression](src/bzip2/encode.gyr) and bounded decompression for resource and stream data |
| [reticulum.stamp](src/stamp/stamp.gyr) | Cost checks and bounded work for destination and path request stamps |
| [reticulum.transport](src/transport/discovery.gyr) | Path requests, signed announces, [forwarding and reverse paths](src/transport/forward.gyr), cache requests, duplicate tracking and [tunnel synthesis](src/transport/tunnel.gyr) |
| [reticulum.link](src/link/link.gyr) | Link payloads, MTU negotiation, [encrypted traffic, identification, liveness and close](src/link/traffic.gyr), [request and response envelopes](src/link/request.gyr) |
| [reticulum.channel](src/channel/channel.gyr) | Typed messages, ordered delivery, retransmission, windows and stream chunks |
| [reticulum.resource](src/resource/resource.gyr) | [Advertisements](src/resource/advert.gyr), segmented transfers, [part requests and map updates](src/resource/transfer.gyr), metadata and proofs |

All encode functions take a caller-owned output buffer. Send only the
returned prefix. On error discard the output. Decoded byte slices borrow
their input, so consume them before reusing its storage. Paths own their
signed announce data. Use separate input and output buffers.

## Send an encrypted message

This host function accepts an announce received on an arbitrary interface.
The caller supplies the expected 16-byte address, obtained out of band or
derived with `reticulum.destination("sample.inbox", &public_key)`.

```gyr
use reticulum
use std.str

fn reply(raw: &[u8], expected: &[u8; 16], ingress: usize,
    now_ms: u64, out: &mut [u8]) -> Result<reticulum.Sent, reticulum.Error> {
    let path = reticulum.discover(raw, ingress, now_ms + 60000)?
    if !str.eq(&path.destination, expected) { return Err(reticulum.Error.Route) }
    reticulum.send(&path, "hello", now_ms, now_ms + 10000, out)
}
```

Give `reply` a 500-byte buffer. Send `&out[..sent.length]` on
`sent.interface_id` and retain `sent.receipt`. Call
`reticulum.acknowledge(&mut sent.receipt, raw_proof, now_ms)` on replies.
A verified proof sets `delivered` once. Discard outstanding receipts at
their absolute expiry. Use your own deadlines for the interface's latency.

At the destination, call
`reticulum.receive(&secret, "sample.inbox", "", raw, &mut plain)`.
The result's `length` gives the plaintext size. After accepting the
message, `reticulum.prove(&secret, &message, &mut out)` produces the
reply to send on the ingress interface. For a 64-byte implicit proof use
`prove_with(&secret, &message, true, &mut out)`. Both formats are accepted
by `acknowledge`. SINGLE messages can come from
anonymous senders. Use link identification when the application needs
to authorize a peer.

[The relay test](tests/transport.gyr) exercises this flow, including a
wrong destination, duplicates, expiry and a proof from the wrong interface.
[The interoperability peer](../../test/reticulum/src/main.gyr) exchanges
messages with Python RNS using files as the datagram interface.

## Publish an address

1. Call `reticulum.generate()` once and protect the 64-byte secret. The
   first half is X25519 private material and the second an Ed25519 seed.
   Keep the same secret to retain the same address.
2. Compute the stamp material once. Keep the candidate between batches.
   A batch that returns `false` can resume on the next tick. Save a
   successful stamp alongside the address. The work can be substantial.
3. Call `reticulum.announce` with increasing Unix seconds, the public
   ratchet or an empty slice, application bytes, the stamp and the desired
   link cost. The host API generates five fresh random bytes per announce.

```gyr
use reticulum
use reticulum.stamp

fn publish(secret: &[u8; 64], candidate: &mut [u8; 14], seconds: u64,
    out: &mut [u8]) -> Result<Option<usize>, reticulum.Error> {
    let pk = reticulum.public_key(secret)
    let material = reticulum.announcement_material("sample.inbox", &pk)
    if !stamp.advance(&material, stamp.DESTINATION_VALUE, candidate, 4096) {
        return Ok(None)
    }
    let n = reticulum.announce(secret, "sample.inbox", seconds, "",
        "online", candidate, stamp.LINK_COST, out)?
    Ok(Some(n))
}
```

Start a detached candidate at `[0; 14]`. Costs are integers in units of
1/256. The defaults are 25 for generating destination stamps, 23.5 for
acceptance, 15.8 rounded to the nearest step for path requests, and 12.5
for links. `transport.verify` accepts a caller-selected cost. Zero also
permits legacy unstamped announces. The lower-level `identity.announce`
takes exactly the application bytes to sign, including any extension.

For ratchets, generate an independent X25519 secret, advertise
`identity.ratchet_public(&private)` and pass the private ratchet to
`receive`. The sender uses the verified path's ratchet automatically.
To receive across rotations, pass an array of private keys, newest first,
to `receive_ratchets(&secret, name, &keys, true, raw, &mut plain)`. The
result includes the matching `ratchet_id`. Setting the fourth argument
to `false` also permits delivery to the long-term identity key. Use fresh
cryptographic randomness for every ephemeral secret and IV supplied to
lower layers.

For GROUP, derive the address with `destination(name, &public_key)`
and provision a separate shared 64-byte key for `group` and
`receive_group`. These functions also accept 32-byte AES-128 token keys
for compatibility. PLAIN uses `plain_destination(name)`, `plain` and
`receive_plain` and carries unencrypted application bytes. At MTU 500 the
direct PLAIN limit is 481 bytes. Direct SINGLE accepts 399 bytes,
and routed SINGLE accepts 383. GROUP and a standard link take 431 each.
The conservative `MDU` and `ENCRYPTED_MDU` constants match Python's
public constants. The larger one-hop limits are `packet.DIRECT_MDU`
and `packet.DIRECT_ENCRYPTED_MDU`.

## Connect two endpoints

Use monotonic milliseconds for link timing and bind each link to the
interface where it was established. Decode the received datagrams with
`reticulum.decode` before each handshake step.

| Side | Call | Transmit |
| --- | --- | --- |
| Initiator | `reticulum.connect(&path, budget, now_ms, &mut out)` | On `Some(a)`, send `out[..a.length]` using the path. On `None`, schedule another batch within your work deadline. |
| Responder | `reticulum.accept(&secret, name, &request, cost, now_ms, &mut out)` | Send `out[..b.length]` with the responder proof. Use the same cost as advertised. |
| Initiator | `reticulum.confirm(&mut a.session, &proof, now_ms, &mut out)` | Send the returned prefix containing the encrypted RTT. |
| Responder | `reticulum.establish(&mut b.session, &rtt, now_ms)` | Both endpoints can now exchange data. |

Use `send_link` and `receive_link` for ordinary DATA, request, response,
channel and encrypted resource controls. `packet.NONE` is the context for
application bytes. For larger links, pass the interface MTU to
`connect_mtu` and `accept_mtu`. Once negotiated, decode with
`packet.decode_mtu(raw, session.mtu)`, reserve `session.mtu` bytes for
output, and limit plaintext to `link.mdu(&session)`. For your own entropy
source use the `link` payload API with `packet.encode_mtu`.
Check inbound link ID, interface, context and expected state before
dispatch. Check each link request for replay by link ID.

- Call `link.poll` on your timer. Send `0xff` unencrypted in KEEPALIVE
  for `Action.Ping`. Forward the byte returned by `receive_keepalive`
  when present. Remove the link on timeout or close.
- `link.identify` and `receive_identity` handle LINKIDENTIFY. Check
  `session.remote` against your authorization policy. The responder starts
  with an anonymous initiator. `link.close` and `receive_close` use LINKCLOSE.
- `link.request_bytes` and `response_bytes` wrap binary values. For
  arbitrary already-encoded MessagePack use `request` and `response`.
  Request timestamps are Unix seconds. The request ID is the first 16
  bytes of the encrypted packet hash, or `resource_request_id` over the
  packed request for a resource. Use `parse_request`, `parse_response`
  and `binary_value` to read the envelopes.

See [routed_link](tests/transport.gyr) and [link vectors](tests/link.gyr).

## Integrate other layers

**Channels on a host.** Once the link is active, create
`var m = reticulum.messages<8>(&session).unwrap()` at each end. Choose
1 to 48 slots per direction. Each slot holds one envelope of up to
431 bytes. See [encrypted_channel_retry](tests/channel.gyr) for both peers.

- Give `send_message` a message type, up to 425 bytes and a 500-byte
  output buffer. Send the returned prefix. On `Error.Window`, wait for
  an acknowledgement before trying again.
- Pass decoded CHANNEL packets to `receive_message` and send the returned
  proof, even for duplicates. Drain `next_message` into a 431-byte buffer
  until it returns `None`. Each message borrows that buffer.
- Pass decoded proofs to `acknowledge_message`. Call `retry_message` on
  timer ticks, send any nonempty result and close on `Error.TimedOut`.

For other sizes, use `messages_sized<W, N>`. Each of the W slots in each
direction holds N bytes including the six-byte envelope header. A message
can carry up to `min(N, link.mdu(&session)) - 6` bytes. Allocate the
session MTU for outgoing packets and N bytes for `next_message`.

**Streams.** On hosts, pass `channel.write_stream` the stream ID, EOF,
the remaining input and a buffer the size of one message payload. It
tries bzip2 and falls back to raw bytes. Send `out[..chunk.length]` with
type `channel.STREAM_DATA`, then advance the input by `chunk.consumed`.
EOF is set only when the last input byte fits. Use `channel.unpack_stream`
with `channel.MAX_CHUNK` (16 KiB) of scratch space to read either format.
The result borrows the envelope or scratch space. See the [stream
test](tests/channel.gyr) for partial writes.

**Channel envelopes.** For direct control, allocate a `channel.new(rtt_ms)`
and separate arrays of
`channel.empty<431>()` slots for sending and receiving. A 48-slot
receive array accommodates the full window. Call `channel.send`, then
send the resulting envelope in CHANNEL. Associate its sequence with
the encrypted packet hash. On receipt, decrypt, call `channel.receive`
and prove accepted packets, including duplicates, using `link.proof`.
Send that payload as PROOF to the link ID with context NONE. Drain
`channel.pop` until zero and `channel.decode` each envelope. Call
`channel.delivered` only after `link.verify_proof`. On timer ticks,
re-encrypt nonempty `channel.retry` results with a fresh IV. A timeout
after five attempts ends the link. Types below `0xf000` belong to
applications. Use `stream` and `read_stream` for STREAM_DATA, including
the stream ID, compression bit and EOF. See [channel tests](tests/channel.gyr).

**Resources on a host.** For one segment up to 1,048,575 bytes, reserve
`token.sealed_len(data.len() + 4)` bytes of ciphertext and
`resource.part_count(size, session.mtu - 36)` part slots. Call
`reticulum.offer_resource` with that storage and an MTU-sized output
buffer. It uses bzip2 when compression reduces the size. Send the returned
prefix as the advertisement. Keep the sender, part table and ciphertext
for `resource.requested` and `resource.part`. Use the first
`sender.ad.size` bytes of ciphertext. For RPCs, metadata, split transfers
or explicit compression policy, use `prepare_resource`, set the relevant
fields on `sender.ad`, then call `advertise_resource`.

On receipt, decrypt RESOURCE_ADV using `receive_link` and call
`resource.decode`. Check the size and flags against your policy before
allocating storage. Use `resource.accept`, `batch` and `receive_part`.
The batch tells you how many parts to expect and whether to wait for
a map update. Once `resource.complete` is true, call `finish_resource`
with scratch space for `resource.segment_size(&ad)` bytes plus four.
It authenticates the ciphertext, limits decompression to the segment size
and verifies the hash. Its `data` borrows the scratch space. Send the
proof in `out[..length]`. Use `request_resource_proof` for a lost proof.
Use `cancel_resource` and `cancelled_resource` to withdraw or reject an
offer. The `sender` argument identifies your role in the transfer.

**Resource payloads.** [The end-to-end transfer](tests/resource_link.gyr) shows
the exact encryption boundaries. Encrypt a fresh four-byte prefix and
the entire segment once with `link.seal_resource`. Use a separate
four-byte salt for `resource.prepare`. Split ciphertext into parts of
`session.mtu - 36` bytes. Encrypt advertisements, requests, map updates
and cancellation hashes separately. Send RESOURCE parts and
PROOF/RESOURCE_PRF directly. Repeat `request` for missing parts on your
timer. After assembly, authenticate with `link.open_resource`, remove
the prefix, decompress if flagged, and call `resource.proof` before
releasing the bytes. The sender checks `verify_proof`. For larger
objects use `split` and `follows`. The first segment includes any metadata
prefix. The [live peer](../../test/reticulum/live/src/main.gyr) demonstrates
a paged resource RPC and a split file transfer with metadata.

**Transport.** Use `transport.request` with a fresh tag and a stamp over
`stamp.path_material`. Validate with `read_request` and deduplicate by
destination and tag. Use `relay_request` to preserve the tag and stamp when
forwarding a query. Store verified paths in a caller-sized array of
`Option<transport.Path>` using `learn` and `lookup`. Set `path.gravity`
to indicate interface preference and mark a failed route `unresponsive`
to allow failover. `rebroadcast` uses
the original signed data and can mark PATH_RESPONSE. Apply your own
airtime limits, expiry and rebroadcast policy. `route` selects a next
hop. `forward` and `relay` use an array of `Option<transport.Reverse>`
for replies and established link traffic. Use `link.clamp_mtu` on the
forwarded request payload when an interface needs a smaller MTU.
`remember` provides bounded replay tracking for authenticated packet
hashes. Handle legitimate channel and resource retransmissions separately.
`cache_request` and `cache_match` support lost proofs. `synthesize` and
`read_tunnel` sign and verify tunnel announcements. Persisting and
rebinding routes, peer trust and nonce tracking are caller decisions.

**Interfaces.** Datagram transports can send the output directly.
For a protected interface, call `ifac.new(network, passphrase, tag_bytes)`
once, then `wrap` on transmit and `unwrap` before packet decoding.
For a stream, apply `framing.encode_hdlc` or `encode_kiss` last. On input,
keep one decoder per stream, feed each byte into the same receive buffer
and consume a nonzero result immediately. Errors discard the damaged
frame. The decoder resynchronizes at the next delimiter. Reserve up to
`2 * (mtu + tag_bytes) + 3` bytes for KISS or HDLC output.

## Compatibility and verification

The target is wire interoperability with [Python RNS 1.6.2](https://pypi.org/project/rns/1.6.2/).
The application chooses adapters, drives the clock and enforces admission
policy. The optional node, sessions and transfer modules handle scheduling
without creating background threads. Tests use isolated local peers,
including a temporary Python shared instance. No existing daemon, radio
or internet connection is required.

Run `./test/run.sh reticulum` for the native tests and available Python
checks. To require the reference tests, install `rns==1.6.2` in an
active Python environment and run `RNS_REQUIRED=1 ./test/run.sh reticulum`.

| Check | Coverage |
| --- | --- |
| [Live endpoint](../../test/reticulum/live.py) | HDLC pipe, PLAIN, SINGLE with implicit proof, GROUP with both token key sizes, links in both directions, peer identification, MTU negotiation and close |
| [Live stream and resources](../../test/reticulum/live/src/main.gyr) | Dropped channel receipt and retry, bzip2 streams, MessagePack RPC, a 78 KB request and response spanning map pages, a split file with metadata and resource rejection |
| [Routed peers](../../test/reticulum/route.sh) | Two Python instances and two Gyr relays, IFAC, tunnel synthesis, stamped path discovery, ratchets, three-hop encrypted delivery, routed link traffic, proofs, teardown and route changes |
| [Shared instance](../../test/reticulum/shared.py) | Python configuration, shared TCP client, escaped HDLC and UDPInterface, then reconnection through a signed discovery record |
| [Interface discovery](../../test/reticulum/discovery.sh) | Python maps for all supported interface types, public and encrypted signed advertisements |
| [Reference formats](../../test/reticulum/run.sh) | 65,538 channel frames each way through sequence rollover, direct packet limits, identity and ratchet files, status/path requests and blocklists |
| [Native state machines](tests/sessions.gyr) | Concurrent links with interleaved resource transfers, keepalives, link replay, close and timeout |
| [Loss simulation](tests/scheduling.gyr) | Dropped advertisement, part, map and proof, duplicates, reordered parts, retries and segment progression |
| [Datagrams](../../test/reticulum/run.sh) | Independent checks of announce signatures, ciphertext, explicit receipts, link transcripts, streams, resource maps and proofs |

The fixtures use precomputed stamps, including a default-cost link
request. The live Python initiator uses a reduced link cost and the
routed link uses zero cost to bound test time. The bzip2 decoder reads
the non-randomized blocks emitted by Python, with levels 1 through 9.
Host helpers use Gyr data stacks for temporary compression storage.

The tests cover the listed protocol flows. The native node uses bounded
tables, 16 adapter slots and a 500-byte forwarding MTU. Direct sessions
support negotiated larger MTUs. The shared client uses TCP for data.
Python's local control RPC, Unix sockets, configuration of physical
devices, background services and daemon databases stay with Python RNS.
No physical radio testing is implied. Python's default interface discovery
policy lists Gyr peers but only automatically connects to qualifying
peers identifying as RNS. See [the policy notes](DISCOVERY.md).

Run `gyr lib matrix reticulum --targets native,atmega328p,rp2040,rp2350,esp32c3`
to check the host suite and the smaller device packet/framing test.
