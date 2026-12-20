#!/bin/sh
# A loopback server and a reconnecting client on a single executor.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reconnect.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
for case_file in retry.gyr secure/retry.gyr; do
	bounded 120 "$gyr" build "$root/test/ws/reconnect/$case_file" -o "$tmp/retry" || exit 1
	bounded 15 "$tmp/retry" >"$tmp/out" || exit 1
	grep -qx 'ws reconnect passed' "$tmp/out"
done
