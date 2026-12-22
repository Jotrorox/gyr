# Raft

The pure Gyr consensus core implements leader elections, log replication,
joint consensus and snapshots. An application supplies ticks and a
deterministic state machine. On Linux and macOS, `raft.disk` and
[`raft.transport`](src/transport/README.md) provide durable checkpoints
and authenticated UDP. The optional [QUIC adapter](quic/README.md) adds
batched replication and resumable file snapshots. The core also works
with caller-provided I/O.

Use `raft = { lib = "raft" }` under `[deps]`, or point `path` at this directory.
Each server owns a `Node`. Plan a pool of 1 through `MEMBERS_MAX`
stable IDs. AVR limits the pool to 5 to fit the peer table and quorum
scratch space in SRAM. Other targets support 31. Use the smallest limit
in the cluster. Membership can change within this pool. A stable group of
three voters tolerates one unavailable voter, five tolerate two.

## First run

This in-memory example shows a group of one. In a persistent application,
follow the durability rules below before exposing any results.

```gyr
use raft

fn main() {
    var node = raft.new()
    raft.init(&mut node, 1, 1, 42).unwrap()
    raft.campaign(&mut node).unwrap()
    let index = raft.propose(&mut node, "increment").unwrap()
    assert(index == 2 && raft.committed(&node) == index)
    assert(raft.entry(&node, 1).unwrap().noop)
}
```

Each leader appends a no-op on election. Committing an entry from the
current term also commits its predecessors. An empty command is distinct
from a no-op.

## Hosted deployment

For the runnable three-process example see [the peer](../../test/raft/src/main.gyr)
and [its manifest](../../test/raft/gyr.toml). Use a trusted private network.
The [transport guide](src/transport/README.md) covers the key, addresses,
event loop, message limits and failure handling. Enable
`features = { net = ["tls"] }` under `[std]` for the standard library HMAC.
The shared key authenticates group traffic. It provides no encryption,
peer isolation within the group or replay defense.

1. Choose one unique nonzero cluster ID, one key, an identical slot
   count and **the same initial voter mask on every server**, including
   learners. Different starting masks can elect independent leaders.
   Never reuse a slot with empty or rolled-back state.
2. Provision a private, durably created directory per server on a local
   filesystem with advisory locking, atomic rename, file sync and directory
   sync. Keep the directory path stable. Call
   `disk.open(dir, cluster, id, members)` to lock it.
3. On the first start only, call
   `disk.start_group(&mut store, &mut node, seed, voters)` or use
   `disk.start(&mut store, &mut node, seed, true)` for all voters.
   On restart use a fresh node with
   `disk.start(&mut store, &mut node, seed, false)`. A missing or corrupt
   checkpoint requires investigation. Never fall back to bootstrap.
4. Keep that node and store together. Drive `raft.tick` and
   `transport.pump` on one event loop. Use `transport.propose`,
   `transport.reconfigure` and `transport.compact`. The adapter calls
   `disk.flush` before sending messages. Apply updates only after a
   successful flush or pump. If using a different transport, call
   `disk.flush(&mut store, &mut node)` yourself after each mutation.
5. On a storage failure, stop serving, close the transport and store and
   recover from the last durable state. A failed write disables the store.
   Preserve both `raft.lock` and `raft.state`. The lock file is also the
   permanent bootstrap marker. Losing a member's durable state requires
   replacing it through a fresh learner slot while a quorum still exists.

Each flush of dirty state writes a complete checksummed checkpoint to a
temporary sibling, syncs it, replaces the previous file and syncs the
directory. Budget disk space for both copies and memory for a full encoded
image. Compact regularly and measure sync latency under load. This adapter
is intended for small replicated state machines. It relies on the host's
sync guarantees. Verify the actual filesystem and power-loss behavior
before deployment.

## Driving the core directly

Serialize access to the node. Choose a tick duration that allows a typical
round trip, including storage latency, to finish well within ten ticks.

1. Initialize a fresh node with `init(&mut node, id, members, seed)`. Supply
   a different seed on each startup if possible. Use `restore` on restart.
2. Call `tick(&mut node)` periodically. Leaders send heartbeats every two
   ticks. Followers and candidates start elections after 10 to 19 ticks
   without a reset. `campaign` starts an election immediately.
3. For an incoming request, call `receive(&mut node, &request)` and hold the
   returned reply until persistence succeeds. For an incoming reply, call
   `respond(&mut node, reply)`.
4. On the leader, `propose(&mut node, bytes)` copies a command and returns
   its provisional index. Followers return `Error.NotLeader`. Use
   `leader(&node)` as a routing hint. Zero means unknown.
5. After each event, persist any changes, send the held reply, then drain
   `poll(&mut node)` until `None`. Send each request to its `target`. Encode
   or copy the borrowed data before mutating the node again. Lost requests
   and replies are retried through heartbeats or a new election.
6. Apply committed updates in order. Pass the last successfully applied
   index to `next_committed(&node, applied)`, starting at zero for an empty
   state machine. Repeat until `None`.

| Update | Action |
|---|---|
| `Snapshot(s)` | Replace application state with `s.data` and advance to `s.index`. |
| `Command(e)` | Apply `e.data` and advance to `e.index`. |
| `Config(e)` | Observe `e.config` and advance to `e.index`. Raft handles the voter change internally. |
| `Noop(i)` | Advance to `i` without changing application state. |

An isolated leader can still accept proposals. A later leader can replace
an uncommitted entry at the same index. Acknowledge a client only after
applying its specific command. Include client request IDs in commands and
deduplicate retries in the state machine if required. For a linearizable
read, replicate a read barrier and wait until that exact barrier is applied.
Leadership alone is insufficient.

## Changing voters

The pool size remains fixed. Bit zero denotes server 1. For example,
`raft.member(1) | raft.member(2) | raft.member(3)` selects three voters.
Use `init_group(&mut node, id, members, seed, voters)` to bootstrap the core
with other slots as learners. Learners receive the full log and snapshots.
Demotion changes voting rights only. Revoke network access and rotate the
group key separately when retiring a trusted server.

* Bring up a learner using its reserved ID and the original bootstrap
  configuration. Wait for the leader's `matched(&node, id)` to reach
  `last_index(&node)`. Pause writes briefly if necessary.
* On the leader, call `reconfigure(&mut node, new_mask)`. A new leader
  must first commit an entry in its own term. `Lagging` means a prospective
  voter is behind. `Busy` means a transition is in progress or the initial
  no-op has yet to commit. New commands pause during the change.
* The returned index identifies the joint entry. It requires separate
  majorities of the outgoing and incoming voters for elections and
  replication. Keep both sets available. Once the joint entry commits,
  the leader automatically appends a final entry under the new majority.
  A departing leader steps down when the final entry commits.
* `config(&node)` reports the latest local configuration, including
  uncommitted changes. Wait for a committed `Update.Config` with the
  requested voters and zero `outgoing`, or a later snapshot confirming
  that state. Do not stop old voters on proposal acceptance alone.
  If a leader fails, its successor may finish the transition or replace
  an uncommitted entry. Recheck the committed configuration before retrying.

## Custom persistence and recovery

**Persist before sending any RPC or reply, applying updates or acknowledging
clients.** Check `dirty(&node)` even after a rejected request or error,
since the node may have observed a higher term.

* Use `var buf: [u8; >..<] = []` and `save(&node, &mut buf)`. This replaces
  the buffer with a complete checkpoint containing the member identity,
  pool size, term, vote, commit index, snapshot, membership and remaining log.
* Atomically store and sync the bytes. For example, append the complete
  checkpoint as a record in [lib/wal](../../docs/wal.md) and wait for
  `wal.append` to succeed. Call `persisted(&mut node)` only after success,
  without intervening mutations. Stop serving on storage failure.
* On restart, create a fresh `raft.new()` and call
  `restore(&mut node, id, members, seed, &buf)` with the latest durable
  checkpoint. It verifies the format, CRC32C, identity and log bounds,
  then starts as a follower. Never reinitialize a member after losing
  its stable state. If application state is durable too, store its applied
  index atomically with that state. Otherwise rebuild from index zero.

Use `compact(&mut node, applied, image)` to replace an applied prefix
with the application snapshot at exactly that index. Include any client
deduplication state. Compaction retains later entries. A lagging follower
receives the snapshot automatically when it needs a compacted entry.
`snapshot`, `entry`, `last_index`, `committed`, `term` and `role` expose
local state for inspection. `entry` can include uncommitted data.

### Application-managed indexed log

For a database or journal, the application can store only changed rows.
The storage layer supplies atomic transactions, data integrity, cluster
identity and exclusive ownership. Initialize the store with a transaction
even if a newly initialized node reports clean. After each event with
dirty state, use these steps while holding the node exclusively.

1. Begin a transaction. Store every field of `hard_state(&node)`, including
   the vote and configuration at the snapshot boundary. If the base changed,
   store `snapshot(&node).unwrap().data` with it. An external file named by
   this field must already be durable.
2. Let `first = replace_from(&node)`. Delete log rows with indexes at or
   below `base` or at or above `first`. Write `entry(&node, i).unwrap()` for
   each index from `first` through `last`, inclusive. Preserve the term,
   no-op bit, both configuration masks and exact command bytes. Vote and
   commit changes alone produce an empty suffix.
3. Commit and sync. Call `persisted(&mut node)` only on success. A paired
   adapter uses `synced` with its handle. On failure stop and recover.

On restart check the database's integrity and cluster identity, then call
`restore_entries(&mut node, id, members, seed, hard, image, &rows)` with a
fresh node, the snapshot data (empty for base zero) and the remaining log
ordered by index. The function checks identity, bounds, contiguous indexes,
terms, entry kinds and configuration transitions before installing a
follower. It copies the retained log into memory, so compact regularly.
The [single-node SQLite example](../../examples/raft_sqlite/src/main.gyr)
stores the changed suffix and a counter in one transaction. Each flush
applies every committed entry, so the commit index doubles as the applied
cursor. The example reopens after compaction and again after a rejected
update to check that the counter and journal roll back together.
See also the [transaction recovery and conflict tests](tests/journal.gyr).

## Transport and limits

`use raft.wire` for the optional versioned binary codec. Pass a request or
reply by reference and a mutable byte slice to `encode_request` or
`encode_reply`. The result is the number of bytes written. Pass one exact
frame to `decode_request` or `decode_reply`. Decoded request data borrows
the frame. Requests need `REQUEST_HEADER` (60) bytes plus the payload,
replies need `REPLY_SIZE` (24) bytes. Payload length is a big-endian u32
at offset 48. Enforce a receive limit before allocating.

The protocol assumes non-Byzantine peers. The transport must isolate
clusters, verify sender identities and protect message integrity. The
single-request codec sends one entry or snapshot per frame. Use
`wire.encode_batch(&node, &request, &mut buf, limit)` immediately after
`poll` to append up to `limit` consecutive entries in one message. The
default is 256. At the receiver, `wire.receive_batch(&mut node, peer, frame)`
returns one cumulative reply. Pass the authenticated sender's slot as
`peer` and flush once before sending the reply. A failed transfer can be
retried from the last acknowledged index. The optional QUIC adapter also
returns the next available index when a follower is missing a prefix.

Budget space for a full checkpoint when using `save` or `disk`. Choose
command and snapshot sizes that fit every member and its transport. `NoSpace` reports insufficient data
stack space. `Exhausted` guards against term or index wraparound. The
hosted UDP adapter accepts commands and snapshots up to 60 KiB each.
The QUIC adapter stores a 44-byte descriptor in the core and transfers
the image file separately in chunks of up to 1 MiB.
There are no leader leases. The current wire and core checkpoint formats
are `GRF2` and `GRS2`. Earlier experimental version 1 frames and checkpoints
are rejected. Use a consistent version across the cluster.

## Verification

Run `gyr test --target atmega328p lib/raft/tests/core.gyr` for the
in-memory core on the AVR simulator. The checkpoint must fit a single
data stack. Budget for the log, snapshot and command bytes separately.

Run `./test/run.sh raft` from the repository root for the package tests,
stress smoke test and POSIX process tests. The [stress harness and
benchmark](../../bench/raft/README.md) support longer seeded runs. See
[cluster.gyr](tests/cluster.gyr) for direct delivery and
[network.gyr](tests/network.gyr) for a lossy transport using the codec.
