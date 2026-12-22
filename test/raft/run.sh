#!/bin/sh
# Real three-process Raft group. Each binds an ephemeral loopback port
# and holds its own durable store through the lifetime of the process.
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-raft.XXXXXX") || exit 2
tmp=$(cd "$tmp" && pwd) || exit 2
cleanup() {
    for f in "$tmp"/*/pid; do
        [ -f "$f" ] || continue
        pid=$(cat "$f")
        kill "$pid" 2>/dev/null
        reap "$pid" 2 >/dev/null 2>&1 || :
    done
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

fail() {
    echo "raft: $*" >&2
    for log in "$tmp"/*/*.log; do
        [ -f "$log" ] && sed "s/^/  /" "$log" >&2
    done
    exit 1
}

start_peer() {
    id=$1
    shift
    (cd "$tmp/$id" && exec "$tmp/peer" "$id" "$@") >"$tmp/$id/current.log" 2>&1 &
    echo "$!" >"$tmp/$id/pid"
}

wait_stage() {
    stage=$1
    shift
    attempt=0
    while [ "$attempt" -lt 200 ]; do
        complete=yes
        for id in "$@"; do
            kill -0 "$(cat "$tmp/$id/pid")" 2>/dev/null || fail "peer $id died"
            grep -q "^applied $stage$" "$tmp/$id/current.log" || complete=no
        done
        [ "$complete" = yes ] && return
        sleep 0.1
        attempt=$((attempt + 1))
    done
    fail "timed out waiting for stage $stage"
}

bounded 180 "$gyr" test --locked "$root/test/raft" || exit 1
bounded 180 "$gyr" build --locked "$root/test/raft" -o "$tmp/peer" || exit 1
dd if=/dev/urandom of="$tmp/key" bs=32 count=1 2>/dev/null || exit 1
for id in 1 2 3; do
    mkdir "$tmp/$id" || exit 1
    start_peer "$id"
done
wait_stage 1 1 2 3

leader=
set --
for id in 1 2 3; do
    if grep -q '^leader$' "$tmp/$id/current.log"; then
        leader=$id
    else
        set -- "$@" "$id"
    fi
done
[ "$#" = 2 ] || fail "expected one leader"
victim=$(cat "$tmp/$leader/pid")
kill -KILL "$victim" || fail "failed to kill leader"
reap "$victim" 3 2>/dev/null
rc=$?
[ "$rc" -gt 128 ] || fail "leader was not killed, status $rc"
rm "$tmp/$leader/pid"
mv "$tmp/$leader/current.log" "$tmp/$leader/previous.log"
touch "$tmp/failover"
wait_stage 2 "$@"

start_peer "$leader" recover
wait_stage 2 1 2 3
grep -q '^applied 1$' "$tmp/$leader/current.log" || fail "missing replay"
printf '%s' "$leader" >"$tmp/member"
mv "$tmp/member" "$tmp/demote"
wait_stage 3 1 2 3
touch "$tmp/promote"
wait_stage 4 1 2 3
touch "$tmp/compact"
wait_stage snapshot 1 2 3

# Crash all members after the snapshots have reached stable storage.
for id in 1 2 3; do
    victim=$(cat "$tmp/$id/pid")
    kill -KILL "$victim" || fail "failed to kill $id"
    reap "$victim" 3 2>/dev/null
    rc=$?
    [ "$rc" -gt 128 ] || fail "peer $id was not killed, status $rc"
    rm "$tmp/$id/pid"
    mv "$tmp/$id/current.log" "$tmp/$id/before-restart.log"
done
for id in 1 2 3; do
    start_peer "$id" recover snapshot
done
wait_stage 5 1 2 3
touch "$tmp/stop"
for id in 1 2 3; do
    reap "$(cat "$tmp/$id/pid")" 5 || fail "peer $id failed"
    rm "$tmp/$id/pid"
done
echo "raft: UDP replication, leader crash, failover, 60 KiB catch-up, voter changes and full snapshot restart passed"

# Exercise the release optimizer as well as the separate authenticated
# control and bulk paths. Read only the test identities in the fixture dir.
bounded 180 "$gyr" build --release --locked "$root/test/raft/quic" -o "$tmp/quic" || exit 1
(cd "$root/lib/quic/tests/fixtures" && bounded 120 "$tmp/quic") || fail "QUIC replication failed"
echo "raft: QUIC missing-prefix retry, resumed snapshot after restart and batched catch-up passed"

bounded 180 "$gyr" build --release --locked "$root/examples/raft_sqlite" -o "$tmp/raft-sqlite" || exit 1
bounded 60 "$tmp/raft-sqlite" || fail "application journal recovery failed"
echo "raft: SQLite suffix persistence, compaction, atomic rollback and restart passed"
