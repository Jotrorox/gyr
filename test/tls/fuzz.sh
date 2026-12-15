#!/bin/sh
# The record layer under a fuzzer (docs/tls.md §9.4): builds
# test/tls/fuzz/fuzz.gyr for this machine's host (with --check-roots when
# ROOTS=1: every store checked against its roots, slower) and runs it for
# SECS seconds with a new seed (from /dev/urandom; SEED=N runs that one):
# rounds of a server fed mutated ClientHello records and random records,
# and of a server and a client over a noisy std.test.pipe.wire. It passes
# when the program ends with its summary and status 0: no round trapped
# or hung. A failure prints the seed.
#
# usage: sh test/tls/fuzz.sh GYR ROOT [SECS]     (default FUZZ_SECS, else 60)
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
secs=${3:-${FUZZ_SECS:-60}}
. "$root/test/timeout.sh"

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac
if [ -z "$native" ]; then
	echo "tls fuzz: skipped: this machine is no host"
	exit 0
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-tlsfuzz.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
roots=
[ "${ROOTS:-0}" = 1 ] && roots=--check-roots
# shellcheck disable=SC2086
if ! (cd "$root/test/tls/fuzz" && "$gyr" build --host "$native" $roots fuzz.gyr -o "$tmp/fuzz") >"$tmp/build" 2>&1; then
	echo "tls fuzz: test/tls/fuzz/fuzz.gyr does not build"
	grep -v 'warning: the instance\|^ \|^$' "$tmp/build" | head
	exit 1
fi
seed=${SEED:-$(od -An -N4 -tu4 /dev/urandom | tr -d ' ')}
bounded $((secs + 60)) "$tmp/fuzz" "$seed" "$secs" >"$tmp/out" 2>&1
rc=$?
if [ $rc -ne 0 ] || ! grep -q '^fuzz: .* no trap$' "$tmp/out"; then
	echo "FAIL tls fuzz: seed $seed (exit $rc; SEED=$seed sh test/tls/fuzz.sh GYR ROOT $secs again)"
	tail -5 "$tmp/out"
	exit 1
fi
echo "tls $(sed -n 's/^fuzz: /fuzz: /p' "$tmp/out")${roots:+ (--check-roots)}"
sed -n 's/^outcomes: /tls fuzz: outcomes: /p' "$tmp/out"
exit 0
