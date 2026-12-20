#!/bin/sh
# Real QUIC on an ephemeral loopback socket. No external service.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
. "$root/test/timeout.sh"
gyr=${1:-"$root/build/gyr"}
case "$gyr" in
    /*) ;;
    *) gyr="$PWD/$gyr" ;;
esac
# Read-only test identities. No certificate tool or external service.
cd "$root/lib/quic/tests/fixtures"
limit=15
if [ -n "${QUIC_GENERATIONS:-}" ]; then limit=600; fi
bounded "$((limit + 15))" "$gyr" test --until "${limit}s" --locked "$root/lib/quic/tests" || exit $?
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/lib/quic/peer_tests" -o "$tmp/peer.exe"
bounded 150 "$tmp/peer.exe" || exit $?
echo 'ok Rift peer protocol and 64 MiB snapshot'
sh "$root/lib/quic/cluster_tests/run.sh" "$gyr" || exit $?
