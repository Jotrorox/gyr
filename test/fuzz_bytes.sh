#!/bin/sh
# Fuzzes bytes.from_bytes<Sample> and bytes.Framed inside the simulator
# for a fixed time (docs/bytes.md §9): builds test/bytes/fuzz.mt for the
# ATtiny85 once, with the write hook's side table (--debug), then runs the
# image again and again, each run with a new random seed that the script
# writes into GPIOR0..2 before the first instruction. The program checks
# every result itself and counts failures in `fails`; a run passes when
# main returns (`break`) with fails 0, no watchdog reset (a trap), within
# the simulated time limit (no hang), and with no simulator error (a
# write-hook hit is one), so `mote sim` exits 0. A failing seed's script
# is kept in $BUILD/fuzz-failures/. POSIX sh; random numbers come from
# /dev/urandom through od.
#
# usage: test/fuzz_bytes.sh [seconds]       (default 60)
# env:   BUILD=dir   build directory (default build-fuzz-bytes; built with ./build.sh)
#        MOTE=path   use this binary instead
#        SEED=a,b,c  run only this seed (three bytes), once

set -u

root=$(cd "$(dirname "$0")/.." && pwd)
secs=${1:-60}
build=${BUILD:-$root/build-fuzz-bytes}
prog=$root/test/bytes/fuzz.mt

if [ -z "${MOTE:-}" ]; then
	OUT=$build "$root/build.sh" >/dev/null || exit 2
	MOTE=$build/mote
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/fuzz_bytes.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
failures=$build/fuzz-failures

if ! "$MOTE" build "$prog" --sim --target attiny85 --debug -o "$work/fuzz.hex" >"$work/build.log" 2>&1; then
	echo "fuzz_bytes: cannot build $prog" >&2
	cat "$work/build.log" >&2
	exit 2
fi

# The address of `fails`, from the build's table of statics.
fails=$("$MOTE" size "$prog" --sim --target attiny85 | awk '$3 == "@fails" { print $2 }')
if [ -z "$fails" ]; then
	echo "fuzz_bytes: no static 'fails' in $prog" >&2
	exit 2
fi

# One run with seed bytes $1 $2 $3; returns 0 when it passed.
run_one() {
	cat >"$work/s.sim" <<EOF
# fuzz_bytes seed $1,$2,$3
at 0us: mem 0x31 $1 $2 $3
until 10s
expect stop break
expect resets 0
expect mem $fails 0
EOF
	if "$MOTE" sim "$work/fuzz.hex" "$work/s.sim" >"$work/out" 2>&1; then
		return 0
	fi
	mkdir -p "$failures"
	keep=$failures/seed-$1-$2-$3.sim
	cp "$work/s.sim" "$keep"
	echo "fuzz_bytes: FAILED with seed $1,$2,$3 (script kept in $keep; run it with"
	echo "  mote sim test/bytes/fuzz.mt $keep)"
	cat "$work/out"
	return 1
}

if [ -n "${SEED:-}" ]; then
	IFS=, read -r a b c <<EOF
$SEED
EOF
	run_one "$a" "$b" "$c" || exit 1
	echo "fuzz_bytes: seed $SEED passed"
	exit 0
fi

end=$(( $(date +%s) + secs ))
runs=0
pool=
while [ "$(date +%s)" -lt "$end" ]; do
	if [ -z "$pool" ]; then
		pool=$(od -An -tu1 -N768 /dev/urandom | tr -s ' \n' '  ')
		pool=${pool# }
	fi
	set -- $pool
	if [ $# -lt 3 ]; then
		pool=
		continue
	fi
	a=$1 b=$2 c=$3
	shift 3
	pool=$*
	run_one "$a" "$b" "$c" || exit 1
	runs=$((runs + 1))
done
echo "fuzz_bytes: $runs seeds in ${secs}s, each run passed (fails 0, no trap, hang or write-hook hit)"
