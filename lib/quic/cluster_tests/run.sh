#!/bin/sh
# One Gyr binary starts two copies of itself on ephemeral loopback ports.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
. "$root/test/timeout.sh"
gyr=${1:-"$root/build/gyr"}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/lib/quic/cluster_tests" -o "$tmp/cluster.exe"
cd "$root/lib/quic/tests/fixtures"
bounded 30 "$tmp/cluster.exe" || exit $?
