#!/bin/sh
# The full executor's Done lines (docs/exec.md §14.10), measured:
#
#   - doc.pdf's "3 cooperative tasks + 2 ISRs" (three/three.gyr) builds in
#     at most 3072 bytes of flash for every part of TARGETS (the second
#     stage included on the RP2040), and its `gyr size --tasks`, `gyr
#     stack` and the simulator's profile of three.run.sim (which checks
#     every call against gyr timing and gyr stack) are locked;
#   - the idle test (three/idle.gyr, ten seconds of a 1 Hz blink) and the
#     three tasks' run are asleep, in WFI, for more than 99 % of the
#     simulated time;
#   - the storm, the server and select (storm/, server/, select/) run
#     under the profile too, on every part of TARGETS.
#
# Each locked output is compared with expected/NAME.txt (UPDATE=1 rewrites
# them). Adding a part is one word in TARGETS.
#
# usage: test/exec/full/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/exec/full
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-full.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
TARGETS="rp2040 rp2350"

# lock NAME DIR CMD...: CMD's stdout, stderr and exit code, run in DIR,
# against expected/NAME.txt
lock() {
	name=$1
	d=$2
	shift 2
	(cd "$dir/$d" && "$gyr" "$@") >"$tmp/$name.out" 2>"$tmp/$name.err" </dev/null
	code=$?
	{
		cat "$tmp/$name.out"
		if [ -s "$tmp/$name.err" ]; then
			echo "--- stderr"
			cat "$tmp/$name.err"
		fi
		echo "--- exit $code"
	} >"$tmp/$name.txt"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/$name.txt" "$exp/$name.txt"
	elif ! cmp -s "$tmp/$name.txt" "$exp/$name.txt"; then
		echo "FAIL $name: output differs from expected/$name.txt"
		diff -u "$exp/$name.txt" "$tmp/$name.txt" | head -n 30 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
}

# asleep NAME PART: the run in $tmp/NAME.out was asleep for more than
# 99 % of its time after the start-up: on the RP2350 the crystal's 64 ms
# (docs/hw.md §15.4), during which the startup polls XOSC_STATUS before
# any executor exists, is left out beyond the 1 ms the line was set with:
# 63.168 ms, 9475200 cycles at 150 MHz.
asleep() {
	off=0
	[ "${2-}" != rp2350 ] || off=9475200
	awk -v name="$1" -v off="$off" '$1 == "time" {
		for (i = 1; i <= NF; i++) if ($i == "asleep") a = $(i - 1)
		t = $2 - off
	} END {
		if (!t || a * 100 <= t * 99) { printf "FAIL %s: asleep %s of %s cycles, not above 99 %%\n", name, a, t; exit 1 }
		printf "%s: asleep %.3f %% of %d cycles\n", name, a * 100 / t, t
	}' "$tmp/$1.out" || fail=$((fail + 1))
}

mkdir -p "$exp"
# the line of doc.pdf's table, from bench/gates.txt (the one place of the numbers)
three=$(awk '$1 == "three" { print $2 }' "$root/bench/gates.txt")
for t in $TARGETS; do
	(cd "$dir/three" && "$gyr" size --target "$t" three.gyr) >"$tmp/size.$t" 2>&1
	n=$(awk '$1 == "flash" { print $2; exit }' "$tmp/size.$t")
	if [ -z "$n" ] || [ "$n" -gt "$three" ]; then
		echo "FAIL three.gyr on the $t: flash ${n:-?} bytes, over $three"
		sed 's/^/      /' "$tmp/size.$t" | head -n 5
		fail=$((fail + 1))
	else
		echo "three.gyr on the $t: $n bytes of flash (at most $three)"
	fi
done
# The locked outputs, for each part: the projects' own (the first of
# TARGETS) as NAME.txt, every other with --target as NAME.PART.txt.
for t in $TARGETS; do
	if [ "$t" = "${TARGETS%% *}" ]; then s= o=; else s=.$t o="--target $t"; fi
	# shellcheck disable=SC2086
	{
		lock three.tasks$s three size --tasks three.gyr $o
		lock three.stack$s three stack three.gyr $o
		lock three.events$s three size --events three.gyr $o
		lock three.timing$s three timing three.gyr $o
		lock three.profile$s three sim three.gyr three.run.sim --profile $o
		lock idle$s three sim idle.gyr idle.run.sim $o
		asleep idle$s "$t"
		asleep three.profile$s "$t"
		lock storm.profile$s storm sim storm.gyr storm.run.sim --profile $o
		lock server.profile$s server sim server.gyr server.run.sim --profile $o
		# select, with_timeout and join: the golden case on the first part
		[ -n "$s" ] && lock select$s select sim select.gyr select.run.sim --profile $o
	}
done
[ $fail -eq 0 ] || exit 1
echo "run.sh: the full executor's lines hold"
