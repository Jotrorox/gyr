#!/bin/sh
# One leg of test/uring/run.sh, where the server runs (natively, or as the
# container's command): the echo server SERVER in the background, then the
# test client (test/net/netclient.c's socket mode) with N connections and
# ROUNDS rounds against the ports the server prints; the client's lines,
# then the server's. Its status: the client's, or the server's when that
# failed. POSIX sh (busybox in the container).
#
# usage: leg.sh SERVER CLIENT N ROUNDS
dir=$(dirname "$0")
out=${TMPDIR:-/tmp}/uring-leg.$$
"$dir/$1" >"$out" 2>&1 &
pid=$!
i=0
while ! grep -q '^listening' "$out" 2>/dev/null; do
	i=$((i + 1))
	if [ "$i" -gt 100 ] || ! kill -0 "$pid" 2>/dev/null; then
		echo "leg: the server did not listen:"
		cat "$out"
		kill "$pid" 2>/dev/null
		rm -f "$out"
		exit 2
	fi
	sleep 0.1
done
ports=$(sed -n 's/^listening //p' "$out")
# shellcheck disable=SC2086
"$dir/$2" -c "$3" -r "$4" sock $ports
code=$?
[ "$code" -ne 0 ] && kill "$pid" 2>/dev/null
wait "$pid"
scode=$?
sed 's/^/server> /' "$out"
rm -f "$out"
[ "$code" -ne 0 ] && exit "$code"
exit "$scode"
