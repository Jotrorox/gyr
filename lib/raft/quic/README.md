# Raft over QUIC

On Linux and macOS, use this optional package to replicate batches and
transfer file-backed snapshots through [QUIC peers](../../quic/README.md).
The [loopback example](../../../test/raft/quic/src/main.gyr) and
[manifest](../../../test/raft/quic/gyr.toml) show both ends. Run
`./test/run.sh raft` from the repository root.

## Connection and persistence

Configure a cluster-specific ALPN, mutual TLS and peer introduction with
the same cluster credentials and a stable name-to-slot mapping. Use
`peers.maintain` with the expected name on outgoing routes and map the
authenticated `peers.welcome` result to a configured slot on incoming
connections. Reject unknown names. Peers belong to one trust domain.
Keep separate control and bulk routes so snapshots can progress while
elections and replication continue.

Serialize mutations of each Raft node. Follow the [durability
rules](../README.md#custom-persistence-and-recovery) with either
`raft.disk` or an application transaction. Persist before sending any RPC,
reply or application result, including after a term change on a rejection.
Stop serving on persistence failure.

- After `raft.poll`, call `raft_quic.batch` to encode votes, heartbeats or
  consecutive entries into a caller-owned buffer. Send the used bytes
  with `await raft_quic.call(&mut route, peer, raft_quic.CONTROL, frame, timeout)`.
  Pass snapshot requests to the bulk path below. Size buffers for the
  largest single command plus 60 bytes, within `quic.MAX_MESSAGE - 2`.
- On the receiving side use `quic.next` and `peers.read`. For a request
  expecting a reply, pass the verified slot, negotiated class, message
  kind and `&buf[2..msg.end]` to `raft_quic.receive` along with the private
  snapshot directory and maximum permitted image length in bytes.
  Persist changes even on errors. For a successful call, encode the
  acknowledgement with `raft_quic.response` into `REPLY_MAX` bytes after
  the flush. Send the used bytes with `await raft_quic.respond` and close
  the stream. Close failed streams too.
- At the sender call `raft_quic.apply` on the node owner for each
  acknowledgement. `None` completes a consensus RPC. A rejection can
  skip a missing prefix without advancing the matched index. `Some(offset)`
  tells a bulk sender where to continue. Only a final Raft reply can
  advance the match. On connection loss reconnect and retry. A heartbeat
  will poll an unacknowledged request again.

## File snapshots

Use a private, durably created directory with one writer per server and
a filesystem supporting atomic rename, file sync and directory sync.
Write a self-contained snapshot of the application at an applied index
to a temporary file inside this directory, close it and pass its path to
`raft_quic.compact`. This consumes the file by renaming it to a name
derived from its SHA-256 digest. The node stores only a 44-byte reference
containing a format marker, byte length and digest. Persist the updated
node. Use this file format consistently for all members.

1. For a polled snapshot request, call `raft_quic.chunk(root, &request,
   offset, &mut buf)`. Start at zero and send the returned frame on
   `raft_quic.BULK`. Use a buffer of `CHUNK_HEADER + CHUNK_MAX` bytes for
   1 MiB chunks, or a smaller window. A header-only buffer queries the
   receiver's current offset after reconnect. The receiver appends only at
   the staged file's current end. Duplicate and out-of-order offsets get
   the expected position. Progress is advisory and may regress on crash.
2. On completion the receiver checks the whole file, syncs it, renames
   it and syncs the directory before installing the reference. Corrupt
   partial images are rejected and removed so the sender can start over.
   A stale term cannot install a snapshot. On restart call `verify` on the
   durable descriptor before serving. For `Update.Snapshot` obtain the
   immutable file via `image_path`, then replace the application state and
   its applied index atomically. Copy the file before modifying it.
3. Application code owns retention and disk quotas. Remove abandoned
   partial files and old images only when no writer, transfer, checkpoint
   or application state still references them.

File operations are synchronous. For long transfers move the disk work
off the node owner. For an authenticated bulk frame, call `observe` on
the owner and persist any changes. A returned acknowledgement completes
that request. On `None`, send that same frame to the disk worker for
`write_chunk`. Pass its owned `Staged` result back to `complete` on
the node owner, flush and send the acknowledgement. This rechecks the
term even if leadership changed during verification. Keep the network
and election clocks running while files are hashed.
