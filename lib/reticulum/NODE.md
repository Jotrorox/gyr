# Running a transport node

Use `reticulum.node` to connect one endpoint to several adapters or run a
relay. The caller owns the node, adapter handles, clock and event loop.
The node keeps paths, validates announcements, schedules discovery and
returns datagrams ready for each adapter. You can also use the lower-level
[transport functions](src/transport/discovery.gyr) independently.

Use the [host dependency and feature settings](README.md) for this module.
A complete [two-relay example](../../test/reticulum/route/src/main.gyr)
connects real Python RNS endpoints over IFAC-protected pipes. The
[node tests](tests/node.gyr) also show how to run endpoints without I/O.

## Set up the adapters

Use a persistent transport identity. Pass its 16-byte identity hash to
`new`. Set the second argument to `true` for a router, or `false` for an
endpoint that learns paths and answers requests for its own destinations.

```gyr
use reticulum.node

fn router(id: &[u8; 16]) -> Result<node.Node<32>, node.Error> {
    var n = node.new<32>(id, true)
    var radio = node.interface(node.Mode.Full, 9600)
    radio.shared_medium = true
    radio.announce_percent = 2
    node.attach(&mut n, 0, &radio)?
    var uplink = node.interface(node.Mode.Gateway, 500000)
    uplink.tunnels = true
    node.attach(&mut n, 1, &uplink)?
    Ok(n)
}
```

Adapter IDs are caller-assigned slots from 0 through 15. Use the same
mapping for input, output and saved routes. Call `detach(&mut n, id, now)`
on disconnect. This discards pending output to that adapter, clears
reverse paths and suspends eligible tunnel routes.

The generic capacity sets separate bounds on paths, reverse routes,
locally published destinations, searches, replay entries, proof cache,
blocked identities, queued transmissions and events. One multicast
transmission occupies one slot until every target has been served or the
item expires. Storage is inline and includes multiple 500-byte buffers
per slot. Choose a capacity that fits your stack and expected load.
Operations scan bounded arrays. Serialize calls on each node.

## Drive the event loop

Pass a nondecreasing millisecond clock as `now` throughout. Use Unix
seconds only for signed announce timestamps and blocklist expiration.

1. Deframe each complete datagram. If IFAC is configured, verify and
   unwrap it first. Call `node.receive(&mut n, id, raw, now)` once per
   datagram. The node copies anything it retains.
2. Call `node.tick(&mut n, now, budget)` regularly, including while idle.
   This expires state and tests up to `budget` candidate stamps for one
   pending local search, rotating among searches. A zero budget still
   runs expiration and refresh checks.
3. Drain `node.next_event(&mut n)` until it returns `None`. Each event
   owns its bytes. The table below describes the work left to the host.
4. Call `node.next_transmission(&mut n, now, &mut out)` with a 500-byte
   buffer until it returns `Ok(None)`. Each `Some(tx)` transfers ownership
   of the send to the caller. Write only `&out[..tx.length]` to adapter
   `tx.interface_id`, applying IFAC and then framing as appropriate.
   Retain a copy if your adapter cannot accept it yet. An empty poll can
   mean that an announcement is waiting for its airtime allocation.

| Event kind | Host action |
| --- | --- |
| `Packet` | Dispatch by destination to a local endpoint, pending receipt or link. Check that it belongs to you and authenticate it before use. Ignore unrelated traffic. |
| `Learned` | Read the verified path with `lookup`. The original announcement is in `raw`. |
| `Expired` | Invalidate saved path references. Start a new search if needed. |
| `Timeout` | A path search expired. Retry with a fresh random tag after any desired backoff. |
| `Refresh` | Sign a fresh local announce with the current time, ratchet and application data and call `publish` again. |
| `Tunnel` | A signed synthesis was accepted. The destination field is the remote identity hash. Decode `raw` with `transport.read_tunnel` for peer metadata. |
| `Restored` | A suspended path is available on the new interface. Look it up again. |

`Timeout` and `Refresh` use `node.INTERFACES` as a sentinel for no adapter.
A large rebind emits as many `Restored` events as fit. The route table is
authoritative. Drain both queues frequently. On `Error.Full`, drain and
run expiration before retrying. Persistent fullness means a table needs
more capacity or time for entries to expire. A short output buffer
leaves the transmission queued. Drop malformed, blocked, duplicate,
unroutable and invalidly signed input without stopping the event loop.

## Announce, find a path and send

Create a signed datagram with `reticulum.announce` and register it with
`node.publish(&mut n, raw, now, interval_ms)`. The node verifies it at
the default destination stamp cost, advertises on eligible adapters,
and retains the signed bytes to answer path requests. A nonzero interval
arms one refresh event. Zero leaves refresh entirely to you. Call
`node.withdraw(&mut n, &destination)` to stop answering.

Call `node.resolve(&mut n, &destination, &tag, now)` with a fresh 16-byte
random tag, for example from `reticulum.iv()`. A returned path is ready
to use. `None` starts or joins a search. Keep ticking with enough work
budget to complete the stamp. The search timeout is at least 15 seconds,
adjusted for slow interfaces, and restarts when the request is queued.
On `Learned`, call `node.lookup(&n, &destination, now)`. Check the expected
address before sending. A path owns the verified key and signed data.
Read `transport.application(&path)` and `transport.ratchet(&path)` as needed.

For encrypted SINGLE traffic call `reticulum.send` with that path and
queue the returned datagram with `node.transmit` on its indicated adapter.
Retain the receipt for `reticulum.acknowledge`. Use `node.send` for an
already prepared SINGLE data packet or link request that still needs a
route header. Use `node.transmit` for direct replies, link frames and
proofs. It caches outgoing resource proofs for three minutes. Use
`node.cache_proof` only with a trusted proof and an absolute expiry.
Incoming cache requests are answered by full packet hash.

Forwarding nodes verify reverse delivery proofs and signed link acceptance.
They enforce interface and hop direction on established links. Pending
reverse paths expire after three minutes and established links after
fifteen minutes of inactivity. The node uses the standard 500-byte MTU
and clamps larger link offers while forwarding. Endpoint crypto, local
link state, resource transfer, application authorization and duplicate
delivery policy stay with the caller.

## Interface policy

- Set bitrate in bits per second. The default two percent announcement
  allowance charges relayed announcements by encoded size. Zero suppresses
  unsolicited relays. Local publications and requested responses bypass
  this limit. Relays add up to 500 ms of jitter and schedule one retry
  after 5.5 seconds, subject to airtime. Hearing two matching local
  rebroadcasts or a downstream relay before the retry suppresses it.
  New traffic can displace an unsent retry when the queue is full.
  Queued unsolicited announcements expire after one minute.
- `announce_interval_ms` limits repeat unsolicited relays for one
  destination. `request_interval_ms` spaces outgoing path requests per
  adapter. Higher `gravity` breaks path ties. Set `shared_medium` to
  allow an announcement back onto its incoming adapter.
- Full and PointToPoint accept announcements and answer known paths.
  Gateway, AccessPoint, Roaming, Boundary and Internal also enable
  recursive search by default. Override `recursive` as needed. Boundary
  searches fan out only to Boundary and Gateway. AccessPoint suppresses
  unsolicited advertisements. Roaming announcements stay off other
  Roaming and Boundary ports, and Boundary announcements stay off Roaming.
  Use `from_internal` and `to_internal` for Internal announcement policy.
- Learned routes last seven days by default, one day on AccessPoint and
  six hours on Roaming. The destination and path request costs use
  `reticulum.stamp` units. A local search meets the highest configured
  path cost. A recursive request travels only where its stamp qualifies.
- After validating management records, call
  `node.set_blocks(&mut n, entries, unix_seconds, now)` to replace the
  active list. The node copies identity hashes and converts deadlines to
  monotonic time. Zero means permanent. It removes blocked routes and
  disconnects bound tunnel peers on the list. Applications must still
  check authorization for direct traffic and existing local sessions.

## Tunnels and restart

Enable `tunnels` on trusted adapters that should accept signed synthesis.
Use `transport.synthesize` with a stable interface hash and fresh nonce
when initiating a tunnel. A disconnected tunnel can recover its routes
for up to ten minutes when a fresh signed synthesis with the same tunnel
ID arrives, even on a different adapter. Replay entries are in memory.
They cover tunnel syntheses for eight hours and path tags for 45 seconds.

To persist routes, iterate indices `0..N` and call
`node.snapshot(&n, index, now, &mut out)` with `node.RECORD_MAX` bytes.
Skip zero lengths. Store each returned prefix with its length and save
time in trusted, integrity-protected storage. Routing metadata, timestamps
and adapter bindings are outside the destination's signature.

After restart, attach the adapters and apply the blocklist first. Then call
`node.restore(&mut n, record, age_ms, now)` for each record, passing elapsed
time since saving. Discard records of unknown age. Restore rechecks the
announcement signature, stamp and active policy. Expired records return
`Ok(false)`. Tunnel paths remain dormant until a matching synthesis.
The native record format stores routes only. Publish local destinations
again and start fresh sessions. Python daemon databases, replay history,
in-flight transfers, hardware drivers and daemon scheduling are outside
this module.
