#!/bin/sh
# std.str's tests natively (docs/stacks.md §8.4): mote test --host on each
# AArch64 host that runs here (macos-aarch64 on an Apple silicon Mac,
# linux-aarch64 natively or in MOTE_CONTAINER; each skipped with a line
# otherwise). In the simulator they run with the rest of std (mote test std).
#
#   sh test/str/host.sh MOTE ROOT

set -u
mote=$1
root=$2
fail=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-str.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) native=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) native=linux-aarch64 ;;
*) native= ;;
esac
for host in macos-aarch64 linux-aarch64; do
	if [ "$host" != "$native" ] && { [ "$host" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "skip  $host: not this machine (MOTE_CONTAINER runs linux-aarch64)"
		continue
	fi
	if (cd "$root" && "$mote" test --host "$host" std/str) >"$tmp/out" 2>&1 &&
		n=$(sed -n 's/^result    \([0-9]*\) passed, 0 failed$/\1/p' "$tmp/out") && [ "${n:-0}" -ge 60 ]; then
		echo "ok    $host: std.str's $n tests"
	else
		cat "$tmp/out"
		echo "FAIL  $host: std.str's tests (at least 60, all passing)"
		fail=1
	fi
done
exit $fail
