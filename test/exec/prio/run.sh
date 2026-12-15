#!/bin/sh
# The priority executors' Done lines (docs/exec.md §15.8), measured on
# every part of TARGETS:
#
#   - motor.gyr and three.gyr: each edge of GPIO2 after the first (which
#     warms the cache) toggles GPIO25 within BOUND cycles of the part's
#     clock, while thread mode spins (and in three.gyr the mid level counts);
#     each edge's cycles are printed; spin.gyr, motor.gyr without the
#     attribute, never toggles GPIO25, so it misses every bound;
#   - nest/nest.gyr, the worst nesting (thread mode, the mid and the high
#     executor, a device interrupt on top): the simulator's watermark lies
#     at or below gyr stack's bound, and within MARGIN bytes of it;
#   - the cost of the one high task: motor.gyr against spin.gyr, flash and RAM;
#   - gyr stack and the profiled run of three.gyr, locked in expected/
#     (NAME.txt for the RP2040, NAME.rp2350.txt; UPDATE=1 rewrites them).
#
# usage: test/exec/prio/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/exec/prio
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-prio.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
TARGETS="rp2040 rp2350"
BOUND=350     # cycles: the derivation is in motor.run.sim
MARGIN=8      # bytes: the realignment the analysis counts and the run may not need

# lock NAME DIR CMD...: CMD's output in DIR against expected/NAME.txt
lock() {
	name=$1
	d=$2
	shift 2
	(cd "$dir/$d" && "$gyr" "$@") >"$tmp/$name.out" 2>&1 </dev/null
	echo "--- exit $?" >>"$tmp/$name.out"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/$name.out" "$exp/$name.txt"
	elif ! cmp -s "$tmp/$name.out" "$exp/$name.txt"; then
		echo "FAIL $name: output differs from expected/$name.txt"
		diff -u "$exp/$name.txt" "$tmp/$name.out" | head -n 30 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
}

# scr DIR SCRIPT PART: the script for PART: on the RP2350, which starts
# main 63.168 ms later (its crystal's start-up, docs/hw.md §15.4), its
# times moved that much (test/sim_shift.sh), else itself.
scr() {
	if [ "$3" = rp2350 ]; then
		sh "$root/test/sim_shift.sh" 63168 <"$1/$2" >"$tmp/late.$2"
		echo "$tmp/late.$2"
	else
		echo "$2"
	fi
}

# latency PROG SCRIPT PART: the cycles from each edge of GPIO2 at 3, 4 and
# 5 ms (63.168 ms later on the RP2350, whose scripts say so) to the next
# change of GPIO25, from the run's VCD.
latency() {
	(cd "$dir" && "$gyr" sim "$1" "$2" --target "$3" --vcd "$tmp/l.vcd") >/dev/null 2>&1 </dev/null
	from=2.5e-3
	[ "$3" != rp2350 ] || from=65.668e-3
	awk -v name="$1 on the $3" -v bound=$BOUND -v from="$from" '
		BEGIN { n = 0; done = 0; max = 0 }
		/^\$comment/ { for (i = 1; i <= NF; i++) if ($(i + 1) == "Hz;") hz = $i }
		/^\$timescale/ { unit = $3 == "fs" ? 1e15 : $3 == "ps" ? 1e12 : 1e9 }
		/^\$var/ { if ($5 == "GPIO2") e = $4; if ($5 == "GPIO25") o = $4 }
		/^#/ { t = substr($0, 2) + 0 }
		substr($0, 2) == e && substr($0, 1, 1) == "0" && t >= from * unit { at[n++] = t }
		substr($0, 2) == o && n > done { c = (t - at[done]) * hz / unit; line = line sprintf(" %d", c + 0.5); if (c > max) max = c; done++ }
		END {
			if (done < 3 || max > bound) { printf "FAIL %s: GPIO25 after the edges:%s cycles (%d of 3 edges answered), bound %d\n", name, line, done, bound; exit 1 }
			printf "%s: GPIO25 toggles%s cycles after the edges (bound %d)\n", name, line, bound
		}' "$tmp/l.vcd" || fail=$((fail + 1))
}

mkdir -p "$exp"
for t in $TARGETS; do
	if [ "$t" = rp2040 ]; then s= m=; else s=.$t m=_$t; fi
	latency motor.gyr "motor$m.run.sim" "$t"
	latency three.gyr "three$m.run.sim" "$t"
	# without the attribute: no answer at all
	(cd "$dir" && "$gyr" sim spin.gyr "$(scr "$dir" spin.run.sim "$t")" --target "$t" --vcd "$tmp/s.vcd") >/dev/null 2>&1
	if awk '/^\$var/ && $5 == "GPIO25" { o = $4 } /^#/ { t = substr($0, 2) + 0 } substr($0, 2) == o && t > 0 { n++ } END { exit n > 1 }' "$tmp/s.vcd"; then
		echo "spin.gyr on the $t: GPIO25 never toggles: without the attribute the control task misses every bound"
	else
		echo "FAIL spin.gyr on the $t: GPIO25 toggles"
		fail=$((fail + 1))
	fi
	# the worst nesting: gyr stack against the watermark
	b=$(cd "$dir/nest" && "$gyr" stack nest.gyr --target "$t" 2>&1 | awk '$1 == "worst" { print $3 }')
	w=$(cd "$dir/nest" && "$gyr" sim nest.gyr "$(scr "$dir/nest" nest.run.sim "$t")" --target "$t" 2>&1 | awk '$1 == "stack" && $2 == "core" { print $4 }')
	if [ -z "$b" ] || [ -z "$w" ] || [ "$w" -gt "$b" ] || [ $((b - w)) -gt $MARGIN ]; then
		echo "FAIL nest.gyr on the $t: gyr stack ${b:-?} bytes, the simulator's watermark ${w:-?} (within $MARGIN below it)"
		fail=$((fail + 1))
	else
		echo "nest.gyr on the $t: gyr stack $b bytes for three levels and a device interrupt, the watermark $w ($((b - w)) below)"
	fi
	# the cost of one high task
	set -- $(cd "$dir" && "$gyr" size motor.gyr --target "$t" 2>&1 | awk '$1 == "flash" { print $2, $7 }') \
		$(cd "$dir" && "$gyr" size spin.gyr --target "$t" 2>&1 | awk '$1 == "flash" { print $2, $7 }')
	[ $# -eq 4 ] && echo "motor.gyr on the $t: $1 bytes of flash, $2 of RAM; without the attribute $3 and $4: the high executor costs $(($1 - $3)) and $(($2 - $4))"
	o=
	[ -n "$s" ] && o="--target $t"
	# shellcheck disable=SC2086
	{
		lock motor.stack$s . stack motor.gyr $o
		lock three.stack$s . stack three.gyr $o
		lock three.profile$s . sim three.gyr "three$m.run.sim" --profile $o
		lock nest.stack$s nest stack nest.gyr $o
		lock nest.profile$s nest sim nest.gyr "$(scr "$dir/nest" nest.run.sim "$t")" --profile $o
	}
done
[ $fail -eq 0 ] || exit 1
echo "run.sh: the priority executors' lines hold"
