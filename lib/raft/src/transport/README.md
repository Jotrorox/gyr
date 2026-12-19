# Hosted Raft transport

`use raft.transport` for a nonblocking UDP socket coupled to
`raft.disk` on macOS and Linux. Enable `features = { net = ["tls"] }`
under `[std]` in the application manifest. This supplies the standard
library HMAC-SHA256 implementation. The adapter runs on the calling thread
and owns no background tasks.

## Deployment assumptions

Use a private, low-loss network with fixed peer addresses and a unique,
nonzero cluster ID. Provision a dedicated random 32-byte group key to
each peer through a protected channel. Keep the key out of arguments,
logs, source and checkpoints. Use a new key and cluster ID for each
new group. Changing this shared key requires coordinated replacement
across peers. A removed voter can still be a learner with the same key.

The transport checks the configured source IP and port, destination ID,
cluster ID, HMAC and inner sender and recipient before passing a message
to Raft. A group key authenticates membership in the trusted group.
Any key holder can speak for another member. The adapter provides
neither confidentiality nor replay protection. Repeated replay could
prevent elections. Restrict access to trusted peers and use an encrypted
tunnel with replay protection across untrusted links.

## Event loop

1. Open a dedicated store and call `disk.start` or `disk.start_group`.
   Always use the same node, store and transport together.
2. Call `transport.bind(&store, local, &key)`. A port of zero asks the OS
   for a free port, available from `transport.local_addr(&t)`. Use a
   stable port for servers. Configure every other slot, including learners,
   with `transport.set_peer(&mut t, id, addr)`. Supply concrete unicast
   endpoints in the same address family. Avoid NAT and scoped addresses.
3. Drive `raft.tick(&mut node)` on a monotonic timer. Call
   `transport.pump(&mut t, &mut store, &mut node)` after each tick,
   after local mutations and frequently between ticks. It flushes dirty
   state before emitting requests or replies, handles up to 128 incoming
   datagrams, then drains outbound requests. Its result counts accepted
   datagrams, including incomplete fragments. Network I/O is nonblocking.
   Durable checkpoint writes are synchronous.
4. Use `transport.propose(&mut store, &mut node, command)` and
   `transport.compact(&mut store, &mut node, index, image)` in place of
   their core equivalents. They enforce the transport limit before
   mutation and flush successful changes. If 256 log entries are still
   uncommitted, proposals return `Error.Backpressure`. Keep pumping and
   limit client retries. Change voters with
   `transport.reconfigure(&mut store, &mut node, voters)`. A proposal returns a tentative
   log index. Apply only `raft.next_committed` updates after a successful
   pump or flush. See the [package guide](../../README.md).
5. Monitor `transport.stats(&t)` for dropped datagrams, send errors and
   the most recent send errno. A failed send counts as a lost packet so
   an unreachable follower cannot block delivery to others. Stop serving
   on pump errors and on any storage failure. Close with
   `transport.close(t)` and `disk.close(store)`. After a storage error,
   recover from the last durable state before resuming.

Each command or snapshot can carry up to `transport.PAYLOAD_MAX` (60 KiB).
The largest UDP payload is 1,181 bytes. A frame spans at most 56 authenticated
chunks. Each fragment is authenticated before assembly, and the complete
frame is checked against its authenticated digest. Each transport holds
one bounded assembly buffer. Small frames can pass while a larger one is
in progress. Heartbeats retry incomplete transfers, rotating the first
fragment to help fill gaps. A small heartbeat ahead of every fragmented
transfer confirms only its predecessor or snapshot boundary.

For an executable three-process example see
[test/raft](../../../../test/raft/src/main.gyr). Its driver kills the
leader, checks that the survivors commit a maximum-size command, restarts
the original process and checks its durable log before reconnection.
It then demotes and promotes that server, kills every process after
compaction and checks that a fresh write commits after a full restart.
