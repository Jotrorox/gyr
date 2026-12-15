#!/bin/sh
# Core blocks with an executor of their own on both parts (docs/cores.md
# §10), measured on every part of TARGETS:
#
#   - every program of this directory with its script (two executors on
#     their own alarms, pin waits and a handler of each program on one
#     vector, a UART core 1 owns, priority executors on both cores, Spsc
#     rings and FIFOs awaited both ways, the shared Channel and Watch):
#     every expectation met, and the write hook silent (each run uses its
#     build's side table);
#   - both cores asleep most of the time in fifo2.gyr, each waking on the
#     other's word: at least 80 % of the cycles after core 1's launch;
#   - the micro executor on both cores: edges.gyr and fifo2.gyr;
#   - an executor of each kind in one image: mixed/lp.gyr (core 1's block
#     on the micro executor by [core.1] exec, core 0 on the full one),
#     mixed/rev.gyr the other way round by --exec N=…, and edges.gyr and
#     fifo2.gyr with one core on each;
#   - pools/pools.gyr: core 1's dynamic pool on a pinned data stack and its
#     tasks' growing arrays, beside core 0's;
#   - chan.gyr at five speed triples (GPIO10, 11, 12 high: core 1's sender,
#     core 0's sender, the receiver slow): all 100 items, in each sender's
#     order, the sum right; watch.gyr at four pairs (GPIO10 the writer slow,
#     GPIO11 core 1 slow): both readers end at the latest value, nothing
#     torn or back, the values core 1 saw printed;
#   - two_async.gyr, test/rp2350/two_cores with an executor on core 1: its
#     frames decoded from the VCD (ws2812.awk), core 1 asleep, and its
#     size against two_cores' printed: what an executor on core 1 costs;
#   - gyr size, stack, --tasks and --events of seven programs locked in
#     expected/ (NAME.txt for the RP2040, NAME.rp2350.txt; UPDATE=1
#     rewrites them).
#
# usage: test/cores/exec/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/cores/exec
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-cores-exec.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
TARGETS="rp2040 rp2350"

lock() {
	name=$1
	shift
	(cd "$dir" && "$gyr" "$@") >"$tmp/$name.out" 2>&1 </dev/null
	echo "--- exit $?" >>"$tmp/$name.out"
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/$name.out" "$exp/$name.txt"
	elif ! cmp -s "$tmp/$name.out" "$exp/$name.txt"; then
		echo "cores:exec: $name differs from expected/$name.txt:"
		diff "$exp/$name.txt" "$tmp/$name.out" | head -n 20 | sed 's/^/      /'
		fail=1
	fi
}

# run PART PROG SCRIPT [FLAGS]: the simulator, every expectation met
# (on the RP2350 SCRIPT's times moved 63.168 ms later: it starts main that
# much later, its crystal's start-up, docs/hw.md §15.4)
run() {
	part=$1 prog=$2 script=$3
	shift 3
	if [ "$part" = rp2350 ]; then
		case $script in /* | [A-Za-z]:/*) ;; *) script=$dir/$script ;; esac
		sh "$root/test/sim_shift.sh" 63168 <"$script" >"$tmp/late.sim"
		script=$tmp/late.sim
	fi
	if (cd "$dir" && "$gyr" sim "$prog" "$script" --target "$part" "$@") >"$tmp/run.out" 2>&1 &&
	   grep -q '^expect    [0-9]* met$' "$tmp/run.out"; then
		return 0
	fi
	echo "cores:exec: $prog $script $* on the $part failed:"
	tail -n 8 "$tmp/run.out" | sed 's/^/      /'
	fail=1
	return 1
}

for part in $TARGETS; do
	sfx=; [ "$part" = rp2040 ] || sfx=.$part
	n=0
	for prog in blink2 edges isr1 uart1 prio1 spsc2 fifo2 chan watch; do
		[ "$prog" = blink2 ] && [ "$part" != rp2040 ] && continue   # its counts are the RP2040's launch
		run "$part" "$prog.gyr" "$prog.run.sim" && n=$((n + 1))
	done
	echo "cores:exec: $part: $n programs ran with their scripts"

	# core 1's dynamic pool on its pinned stack and its tasks' growing arrays
	printf 'until 20ms\nexpect GPIO2 toggles 12\nexpect GPIO3 toggles 0\n' >"$tmp/p.sim"
	run "$part" pools/pools.gyr "$tmp/p.sim" &&
		echo "cores:exec: $part: core 1's twelve clients from its pinned stack, each array summed right"

	# both cores asleep between the words of fifo2.gyr
	if run "$part" fifo2.gyr fifo2.run.sim; then
		awk -v part="$part" '
		$1 == "time" { total = $2; asleep0 = $8 }
		$1 == "core" && $2 == "1" { asleep1 = $5 }
		$1 == "sio" && $3 == "1" && $4 == "launched" { launch = $6 }
		END {
			n = total - launch
			printf "cores:exec: %s fifo2: core 0 asleep %.1f %%, core 1 asleep %.1f %% of the %d cycles after the launch\n", part, 100 * asleep0 / n, 100 * asleep1 / n, n
			exit asleep0 / n < 0.8 || asleep1 / n < 0.8
		}' "$tmp/run.out" || fail=1
	fi

	# the micro executor on both cores
	printf 'until 4ms\nat 1500us: GPIO4 low\nat 1510us: GPIO4 z\nat 1600us: GPIO5 low\nat 1610us: GPIO5 z\nexpect GPIO1 toggles 1\nexpect GPIO2 toggles 1\n' >"$tmp/em.sim"
	printf 'until 30ms\nexpect GPIO1 toggles 20\nexpect GPIO2 toggles 20\nexpect GPIO3 toggles 0\nexpect GPIO4 toggles 0\n' >"$tmp/fm.sim"
	run "$part" edges.gyr "$tmp/em.sim" --exec micro &&
		run "$part" fifo2.gyr "$tmp/fm.sim" --exec micro &&
		echo "cores:exec: $part: edges and fifo2 on the micro executor of each core"

	# an executor of each kind in one image (docs/cores.md §2): mixed/'s
	# [core.1] exec = "micro" beside a full core 0, the other way round
	# from the command line, and the both-micro programs with one core full
	run "$part" mixed/lp.gyr mixed/lp.run.sim &&
		run "$part" mixed/rev.gyr mixed/rev.run.sim --exec micro --exec 1=full &&
		run "$part" edges.gyr "$tmp/em.sim" --exec 1=micro &&
		run "$part" fifo2.gyr "$tmp/fm.sim" --exec micro --exec 1=full &&
		echo "cores:exec: $part: a full and a micro executor in one image, each way"

	# the Channel at five speeds, the Watch at four
	line=
	for s in "low low low" "high low low" "low high low" "high high high" "low low high"; do
		set -- $s
		printf 'until 8ms\nat 0us: GPIO10 %s\nat 0us: GPIO11 %s\nat 0us: GPIO12 %s\nexpect GPIO1 high at 8ms\nexpect GPIO2 toggles 50\nexpect GPIO3 low at 8ms\n' \
			"$1" "$2" "$3" >"$tmp/c.sim"
		run "$part" chan.gyr "$tmp/c.sim" && line="$line $1/$2/$3"
	done
	echo "cores:exec: $part chan: 100 of 100 items, each sender's in order, at$line"
	line=
	for s in "low low" "high low" "low high" "high high"; do
		set -- $s
		printf 'until 10ms\nat 0us: GPIO10 %s\nat 0us: GPIO11 %s\nexpect GPIO2 high at 10ms\nexpect GPIO3 low at 10ms\nexpect GPIO5 high at 10ms\nexpect GPIO6 low at 10ms\n' \
			"$1" "$2" >"$tmp/w.sim"
		if run "$part" watch.gyr "$tmp/w.sim" --vcd "$tmp/w.vcd"; then
			seen=$(awk '$1 == "$var" && $5 == "GPIO4" { id = $4 } /^#/ { next }
				id != "" && length($0) == 1 + length(id) && substr($0, 2) == id { n++ }
				END { print n - 1 }' "$tmp/w.vcd")
			line="$line $1/$2: $seen"
		fi
	done
	echo "cores:exec: $part watch: both readers at the latest of 200, GPIO4 changes on core 1, a value each and its set-up (writer/reader speed: changes)$line"

	# an executor on core 1: two_async against two_cores
	printf 'until 60ms\nat 20ms: uart GPIO1 115200 "Gyr\\n"\nuart GPIO0 115200\nexpect uart GPIO0 "Gyr\\n"\n' >"$tmp/tc.sim"
	if run "$part" two_async.gyr "$tmp/tc.sim" --vcd "$tmp/tc.vcd"; then
		awk -v name="two_async ($part)" -f "$root/test/rp2350/ws2812.awk" "$tmp/tc.vcd" || fail=1
		a=$(cd "$dir" && "$gyr" size two_async.gyr --target "$part" | awk 'NR == 1 { print $2, $7 }')
		b=$("$gyr" size "$root/test/rp2350/two_cores" --target "$part" | awk 'NR == 1 { print $2, $7 }')
		awk -v a="$a" -v b="$b" -v part="$part" -f /dev/stdin "$tmp/run.out" <<'AWK' || fail=1
$1 == "time" { total = $2 }
$1 == "core" && $2 == "1" { asleep1 = $5 }
$1 == "sio" && $2 == "core" && $4 == "launched" { launch = $6 }
END {
	# of the time after core 1's launch: it is held in the boot ROM
	# before (64 ms on the RP2350, its crystal's start-up, docs/hw.md §15.4)
	total -= launch
	split(a, x, " "); split(b, y, " ")
	printf "cores:exec: %s two_async: core 1 asleep %.1f %% after its launch; flash %d bytes against two_cores' %d: an executor on core 1 costs %d bytes of flash and %d of RAM\n", part, 100 * asleep1 / total, x[1], y[1], x[1] - y[1], x[2] - y[2]
	exit asleep1 / total < 0.9
}
AWK
	fi

	lock "size$sfx" size blink2.gyr --target "$part"
	lock "stack_isr1$sfx" stack isr1.gyr --target "$part"
	lock "stack_prio1$sfx" stack prio1.gyr --target "$part"
	lock "tasks_prio1$sfx" size --tasks prio1.gyr --target "$part"
	lock "events_edges$sfx" size --events edges.gyr --target "$part"
	lock "size_two_async$sfx" size two_async.gyr --target "$part"
	lock "size_mixed$sfx" size mixed/lp.gyr --target "$part"
	lock "stack_mixed$sfx" stack mixed/rev.gyr --exec micro --exec 1=full --target "$part"
	lock "events_mixed$sfx" size --events mixed/lp.gyr --target "$part"
done
exit "$fail"
