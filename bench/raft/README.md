# Raft stress and in-memory performance

Run from the repository root with a built Gyr compiler. The first command is
a smoke test and the next two run 4.8 million lossy ticks each. The last
one includes live voter changes.

```sh
build/gyr run --locked bench/raft -- 32 1024 1 1
build/gyr run --locked bench/raft -- 25000 1000000 123
build/gyr run --locked bench/raft -- 25000 0 123 1
```

Arguments in order are stress epochs (default 1,000, maximum 25,000),
benchmark proposals (default 100,000, maximum 10,000,000), a u64 seed
(default 1) and dynamic membership (0 or 1, default 0). Zero epochs skips stress, zero proposals skips the benchmark.
Reproduce failures with the same arguments and compiler revision.

## Fault schedule

Three servers run for 192 ticks per epoch. By default all three are
voters. In dynamic mode the leader occasionally attempts to switch to
one of the seven nonempty voter sets. Changes can pause while new voters
catch up or a quorum is unavailable. Every leader can propose
unique increments. A seeded network encodes requests and replies through
`raft.wire`, drops packets on queue collisions, and delivers others in
random order, sometimes more than once. From ticks 48 through 143 it
isolates the most recently observed leader. Every eighth epoch and the
last epoch end with 100 additional reliable ticks to check convergence.

All nodes save checkpoints at each epoch boundary. The next epoch
restores fresh nodes while keeping queued packets in flight. Each replica
compacts its applied prefix after 12 new entries. The harness keeps an
independent in-memory history across epochs and checks the following.

- Each term elects at most one leader. Term and commit indices never regress.
- Each applied command, configuration or no-op agrees with the first observed commit
  at that index, including its term. Every snapshot agrees with the running
  total at the snapshot index.
- Recovery preserves term and commit index. Replay, pre-compaction audits
  and final convergence checks validate retained committed records.
- After healing, all three logs end at the same committed index, with the
  same term and leader.

## Timing

The benchmark submits one 128-byte command at a time to a stable leader.
It synchronously delivers RPCs until all three replicas have committed
the command. It measures the core on one thread, excluding wire encoding,
sockets, disk I/O and sync latency.

Throughput includes checkpoint encoding and recovery of one replica,
plus compaction of all three, every 256 proposals and at the end. The
reported maintenance times are means per operation. Replication latency
excludes maintenance and reports percentiles of per-command means over
32-command windows to accommodate coarse host clocks. The last window
and batch may be shorter. Timing is informational and has no pass threshold.
