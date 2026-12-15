#!/bin/sh
# Core blocks on both parts (docs/cores.md §10), measured on every part of
# TARGETS:
#
#   - frames.gyr, the ring: for each pair of speeds (GPIO10 high slows core
#     1, GPIO11 high slows core 0) every frame offered is pushed or
#     dropped (GPIO1 + GPIO4 toggles = 40), every frame pushed is
#     consumed whole and in order (GPIO2 = GPIO1, GPIO3 never high); the
#     counts are printed;
#   - fifo.gyr (the SIO FIFO) and ring.gyr (a ring, its doorbell) awaited
#     on core 0, on the full and on the micro executor: twenty values in
#     order, and core 0 asleep for at least 85 % of the time after core
#     1's launch;
#   - gyr size and gyr stack of frames.gyr and stack.gyr, one line per
#     core, locked in expected/ (NAME.txt for the RP2040, NAME.rp2350.txt;
#     UPDATE=1 rewrites them);
#   - the write hook silent on both programs (their builds' side tables),
#     and firing on a table that puts core 0's stack under core 1's code
#     (hook.regions: core 1's own stack named core 0's).
#
# usage: test/cores/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/cores
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-cores.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
TARGETS="rp2040 rp2350"
FRAMES=40

# lock NAME CMD...: CMD's output in test/cores against expected/NAME.txt
lock() {
	name=$1
	shift
	(cd "$dir" && "$gyr" "$@") >"$tmp/$name.out" 2>&1 </dev/null
	echo "--- exit $?" >>"$tmp/$name.out"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/$name.out" "$exp/$name.txt"
	elif ! cmp -s "$tmp/$name.out" "$exp/$name.txt"; then
		echo "cores: $name differs from expected/$name.txt:"
		diff "$exp/$name.txt" "$tmp/$name.out" | head -n 20 | sed 's/^/      /'
		fail=1
	fi
}

# toggles PIN: PIN's logic changes in $tmp/out.vcd after its first level
toggles() {
	awk -v pin="$1" '
	$1 == "$var" && $5 == pin { id = $4 }
	/^#/ { next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1) == "1"
		if (seen && v != lv) n++
		seen = 1; lv = v
	}
	END { print n + 0 }' "$tmp/out.vcd"
}

for part in $TARGETS; do
	sfx=; [ "$part" = rp2040 ] || sfx=.$part
	# the RP2350 starts main 63168 us later (its crystal's start-up,
	# docs/hw.md §15.4): its scripts' times move that much
	late=0
	[ "$part" != rp2350 ] || late=63168
	line=
	for c in low high; do
		for p in low high; do
			printf 'until 5ms\nat 0us: GPIO10 %s\nat 0us: GPIO11 %s\n' "$c" "$p" |
				sh "$root/test/sim_shift.sh" "$late" >"$tmp/f.sim"
			if ! (cd "$dir" && "$gyr" sim frames.gyr "$tmp/f.sim" --target "$part" --vcd "$tmp/out.vcd") \
				>"$tmp/f.out" 2>&1; then
				echo "cores: frames.gyr on the $part ($c, $p) failed:"
				sed 's/^/      /' "$tmp/f.out" | tail -n 8
				fail=1
				continue
			fi
			pushed=$(toggles GPIO1) got=$(toggles GPIO2) bad=$(toggles GPIO3) dropped=$(toggles GPIO4)
			if [ $((pushed + dropped)) -ne $FRAMES ] || [ "$got" -ne "$pushed" ] || [ "$bad" -ne 0 ]; then
				echo "cores: frames.gyr on the $part (core 1 $c, core 0 $p): pushed $pushed, dropped $dropped," \
					"consumed $got, bad $bad"
				fail=1
			fi
			line="$line $pushed/$dropped"
		done
	done
	echo "cores: $part frames pushed/dropped (fast, slow core 0, slow core 1, both slow):$line"

	for ex in full micro; do
	for prog in fifo ring; do
	sh "$root/test/sim_shift.sh" "$late" <"$dir/$prog.run.sim" >"$tmp/$prog.run.sim"
	if (cd "$dir" && "$gyr" sim $prog.gyr "$tmp/$prog.run.sim" --target "$part" --exec $ex) >"$tmp/fifo.out" 2>&1 &&
		grep -q '^expect    3 met$' "$tmp/fifo.out"; then
		launch=$(awk '$1 == "sio" && $3 == "1" { print $6 }' "$tmp/fifo.out")
		awk -v launch="$launch" -v part="$part" -v prog="$prog ($ex)" '
		$1 == "time" { total = $2; asleep = $8 }
		END {
			share = asleep / (total - launch)
			printf "cores: %s %s: core 0 asleep %d of the %d cycles after core 1'"'"'s launch (%.1f %%)\n", part, prog, asleep, total - launch, 100 * share
			exit share < 0.85
		}' "$tmp/fifo.out" || fail=1
	else
		echo "cores: $prog.gyr ($ex) on the $part failed:"
		sed 's/^/      /' "$tmp/fifo.out" | tail -n 8
		fail=1
	fi
	done
	done

	lock "size$sfx" size frames.gyr --target "$part"
	lock "stack$sfx" stack stack.gyr --target "$part"
	lock "frames_stack$sfx" stack frames.gyr --target "$part"
done

# The write hook: silent on the programs' own tables (each gyr sim of a
# .gyr above used its build's), firing on a wrong one.
"$gyr" build "$dir/frames.gyr" --target rp2040 --sim --debug -o "$tmp/hook.hex" >/dev/null 2>&1 || {
	echo "cores: frames.gyr does not build with --debug"
	fail=1
}
lo=$(awk '$NF == "stack" && $(NF-1) == "1'"'"'s" { print $4 }' "$tmp/hook.regions")
top=$(awk '$NF == "stack" && $(NF-1) == "1'"'"'s" { print $5 }' "$tmp/hook.regions")
pc=$(awk '$NF == "stack" && $(NF-1) == "0'"'"'s" { print $2, $3 }' "$tmp/hook.regions")
{
	echo "version 1"
	echo "region $pc $lo $top core 1's own stack, named core 0's"
} >"$tmp/wrong.regions"
cp "$tmp/hook.hex" "$tmp/wrong.hex"
cp "$tmp/hook.fmt" "$tmp/wrong.fmt" 2>/dev/null
printf 'until 3ms\nat 0us: GPIO10 low\nat 0us: GPIO11 low\n' >"$tmp/w.sim"
if (cd "$dir" && "$gyr" sim "$tmp/wrong.hex" "$tmp/w.sim" --target rp2040) >"$tmp/w.out" 2>&1 ||
	! grep -q "hits region 'core 1's own stack, named core 0's'" "$tmp/w.out"; then
	echo "cores: the write hook did not fire on a wrong table:"
	sed 's/^/      /' "$tmp/w.out" | tail -n 5
	fail=1
else
	echo "cores: the write hook fires on core 1's stores into a stack the table gives to core 0"
fi
[ "$fail" -eq 0 ]
