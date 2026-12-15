#!/bin/sh
# The ws2812 driver and the Phase 2 gate in the simulators (docs/drivers.md
# §9, docs/hw.md §14), what needs more than a golden case:
#
#   1. the timelines: the frame programs of m328p/, rp2040/ and
#      rp2350_cpu/ against rp2350/'s (PIO): the same 192 bits, every high
#      within the contract's tolerance of the PIO run's (one core cycle of
#      the slower side: 62.5 ns at 16 MHz), and the bit periods inside a
#      pixel within it of 1250 ns;
#   2. the gate, std/drivers/ws2812/examples/two_cores.gyr, on PART (the
#      RP2350 and the RP2040): built as a UF2 file, at most bench/gates.txt's
#      gate line (without the RP2040's 256-byte second stage), a line per
#      core; booted from that file in the simulator (the IMAGE_DEF, the
#      second stage), core 1 launched, for 70 ms with "Gyr\n" on UART0's RX
#      at 20 ms: the echo on its TX, the frames on GPIO16 through the
#      simulator's ws2812 decoder (frame 0 the rainbow at hue 0, every time
#      inside the datasheet's windows) and through vcd.awk over the VCD,
#      whose summary must equal the committed test/hw/PART/ws2812.vcd.txt
#      (the gate's evidence; UPDATE=1 rewrites it); the frame log decoded
#      from UART1 (GPIO4) as the monitor would, frames 0, 1, 2, 3; then
#      `gyr sim --log` of the example for 200 ms passes check_ws2812.sh,
#      and on the RP2350 its records are the committed ten minutes' first;
#      the same with an executor on core 1 (async/two_cores_async.gyr,
#      the driver's send awaited): at most the gate line, the echo, frame
#      0, the frame log, core 1 asleep at least 90 % after its launch;
#   3. the IR of the two builds (docs/drivers.md §9.5): core 1's program
#      the same but for constants and the RP2350's pad isolation, and no
#      function of the image differing beyond constants but the HAL's few
#      that the manifests make differ;
#   4. check_ws2812.sh: on the committed simulator log
#      test/hw/rp2350/ws2812.sim.log (ten minutes), on the board's
#      test/hw/rp2350/ws2812.log when it is there, and refusing what it
#      must on edited copies (a record lost, a restart, a slow strip, a
#      stall, a short log, bad usage).
#
#   sh test/drivers/ws2812/run.sh GYR ROOT
set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/drivers/ws2812
ex=$root/std/drivers/ws2812/examples/two_cores.gyr
tmp=$(mktemp -d "${TMPDIR:-/tmp}/ws2812.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM
fail=0
ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; [ -f "$tmp/out" ] && sed 's/^/      /' "$tmp/out" | head -n 20; fail=1; }
# same NEW COMMITTED NAME: NEW equals COMMITTED (UPDATE=1 rewrites it)
same() {
	if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$1" "$2"; then
		cp "$1" "$2"
		echo "UPDATED ${2#"$root"/}"
	fi
	if cmp -s "$1" "$2"; then
		ok "$3"
	else
		diff "$2" "$1" >"$tmp/out" 2>&1
		bad "$3: differs from ${2#"$root"/} (UPDATE=1 rewrites it)"
	fi
}
lim() { awk -v n="$1" '$1 == n { print $2 }' "$root/bench/gates.txt"; }

# highs VCD SIGNAL: one line per high: its length and the time from the
# rise before it (0 for a rise after 2 us low: a pixel's first bit), in ns.
highs() {
	awk -v sig="$2" '
	$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
		mul = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
	$1 == "$var" && $5 == sig { id = $4 }
	/^#/ { now = substr($0, 2) * mul; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1)
		if (v == "1" && lv != "1") { per = (r && now - f < 2000) ? now - r : 0; r = now }
		if (v != "1" && lv == "1") { printf "%.1f %.1f\n", now - r, per; f = now }
		lv = v
	}' "$1"
}

# 1. The timelines against the RP2350's PIO.
for d in rp2350 m328p rp2040 rp2350_cpu; do
	pin=GPIO16
	[ "$d" = m328p ] && pin=PB0
	u=3   # ms; 64 more on the RP2350's projects, which start main that much later (docs/hw.md §15.4)
	case $d in rp2350*) u=67 ;; esac
	if ! (cd "$dir/$d" && "$gyr" sim frame.gyr --until "${u}ms" --vcd "$tmp/$d.vcd") >"$tmp/out" 2>&1; then
		bad "$d: frame.gyr does not run"
		continue
	fi
	highs "$tmp/$d.vcd" "$pin" >"$tmp/$d.txt"
done
for d in m328p rp2040 rp2350_cpu; do
	awk -v name="$d" 'NR == FNR { h[NR] = $1; n = NR; next }
	{
		k++
		hb = h[k] > 625; b = $1 > 625
		if (hb != b) { printf "bit %d is %d on the PIO, %d here\n", k, hb, b; bad = 1; exit }
		d = h[k] - $1; if (d < 0) d = -d
		if (d > 62.5) { printf "bit %d: a high of %.1f ns, the PIO'"'"'s %.1f\n", k, $1, h[k]; bad = 1 }
		if ($2 > 0) { e = $2 - 1250; if (e < 0) e = -e; if (e > 62.5) { printf "bit %d: a period of %.1f ns\n", k, $2; bad = 1 } }
	}
	END { if (k != n || n != 192) { printf "%d bits here, %d on the PIO (192 wanted)\n", k, n; bad = 1 } exit bad }' \
		"$tmp/rp2350.txt" "$tmp/$d.txt" >"$tmp/out" 2>&1 &&
		ok "$d: frame.gyr's 192 bits as the RP2350's PIO sends them, within 62.5 ns" ||
		bad "$d: frame.gyr's timeline against the RP2350's PIO"
done

# 2. The gate on each part.
printf 'until 70ms\nat 20ms: uart GPIO1 115200 "Gyr\\n"\nuart GPIO0 115200\nws2812 GPIO16\nexpect uart GPIO0 "Gyr\\n"\nexpect ws2812 GPIO16 timing\nexpect ws2812 GPIO16 frame 0 "ff0000 cf3000 9f6000 6f9000 3fc000 0ff000 00de21 00ae51 007e81 004eb1 001ee1 1200ed 4200bd 72008d a2005d d2002d"\n' >"$tmp/gate0.sim"
for part in rp2350 rp2040; do
	# the RP2350 starts main 63168 us later (its crystal's start-up,
	# docs/hw.md §15.4): its runs are that much longer
	late=0
	[ "$part" != rp2350 ] || late=63168
	sh "$root/test/sim_shift.sh" "$late" <"$tmp/gate0.sim" >"$tmp/gate.sim"
	if ! (cd "$tmp" && "$gyr" build "$ex" --target "$part" -o "$tmp/gate.uf2") >"$tmp/build.txt" 2>&1; then
		cp "$tmp/build.txt" "$tmp/out"
		bad "$part: the gate does not build"
		continue
	fi
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/build.txt")
	[ "$part" = rp2040 ] && n=$((n - 256))
	cores=$(awk '$1 == "core" { printf "%score %s %s", s, $2, $4; s = ", " } $1 == "shared" { printf ", shared %s", $3 }' "$tmp/build.txt")
	if [ -n "$n" ] && [ "$n" -le "$(lim gate)" ] && [ -n "$cores" ]; then
		ok "$part: the gate is $n bytes ($cores), at most $(lim gate)"
	else
		cp "$tmp/build.txt" "$tmp/out"
		bad "$part: the gate is ${n:-no} bytes, over $(lim gate)"
	fi
	"$gyr" sim "$tmp/gate.uf2" "$tmp/gate.sim" --vcd "$tmp/gate.vcd" >"$tmp/sim.txt" 2>&1
	rc=$?
	cp "$tmp/sim.txt" "$tmp/out"
	case $part in
	rp2350) booted="^boot      the boot ROM's start: the IMAGE_DEF at" ;;
	rp2040) booted="^boot      the boot ROM's start: the second stage's CRC-32 .* checked" ;;
	esac
	if [ "$rc" -eq 0 ] && grep -q '^expect    3 met$' "$tmp/sim.txt" && grep -q "$booted" "$tmp/sim.txt" &&
		grep -q '^sio       core 1 launched' "$tmp/sim.txt"; then
		ok "$part: gate.uf2 booted, core 1 launched, the echo and frame 0 decoded, every time in its window"
	else
		bad "$part: gate.uf2's run"
	fi
	if awk 'BEGIN { k = 0 } $1 == "log" && $3 == "info" && $4 == "frame" { if ($5 != k) exit 1; k++ } END { exit k < 4 }' \
		"$tmp/sim.txt"; then
		ok "$part: the frame log on UART1 (GPIO4): frames 0 to $(grep -c '^log .* frame ' "$tmp/sim.txt" | awk '{ print $1 - 1 }'), in order"
	else
		bad "$part: the frame log"
	fi
	{
		echo "# test/hw/$part/ws2812.vcd.txt: the simulator's evidence for the Phase 2 gate (docs/hw.md §14.2), not a board's:"
		echo "# std/drivers/ws2812/examples/two_cores.gyr built for the $part as a UF2 file, booted from it and run for 70 ms from its start;"
		echo "# GPIO16 of its VCD summarised by test/drivers/ws2812/vcd.awk (test/drivers/ws2812/run.sh; UPDATE=1 rewrites it)"
		awk -v sig=GPIO16 -v rainbow=1 -f "$dir/vcd.awk" "$tmp/gate.vcd"
	} >"$tmp/vcd.txt" 2>&1 || { cp "$tmp/vcd.txt" "$tmp/out"; bad "$part: vcd.awk over the gate's VCD"; }
	same "$tmp/vcd.txt" "$root/test/hw/$part/ws2812.vcd.txt" "$part: the gate's WS2812 timing over the VCD"
	if (cd "$tmp" && "$gyr" sim "$ex" --target "$part" --until "$((200000 + late))us" --log "$tmp/frames.log") >/dev/null 2>&1 &&
		sh "$root/test/hw/check_ws2812.sh" -P "$part" -m 0.15 "$tmp/frames.log" >"$tmp/out" 2>&1; then
		ok "$part: gyr sim --log of 200 ms passes check_ws2812.sh ($(sed -n 's/^period    \([0-9.]*\) ms.*/\1 ms a frame/p' "$tmp/out"))"
	else
		bad "$part: the simulator's frame log against check_ws2812.sh"
	fi
	# the committed ten minutes are this build's: their first frames are
	# the 200 ms run's, time for time (else make the log again, docs/hw.md
	# §14.4)
	if [ "$part" = rp2350 ]; then
		grep -v '^#' "$tmp/frames.log" >"$tmp/short"
		k=$(grep -c . "$tmp/short")
		grep -v '^#' "$root/test/hw/rp2350/ws2812.sim.log" | head -n "$k" >"$tmp/long"
		if [ "$k" -ge 12 ] && cmp -s "$tmp/short" "$tmp/long"; then
			ok "$part: the 200 ms run's $k frame records are test/hw/rp2350/ws2812.sim.log's first $k"
		else
			diff "$tmp/long" "$tmp/short" >"$tmp/out" 2>&1
			bad "$part: the 200 ms run's frame records against test/hw/rp2350/ws2812.sim.log (make it again: docs/hw.md §14.4)"
		fi
	fi
done

# 2b. The gate with an executor on core 1 (async/two_cores_async.gyr: the
# driver's send awaited): at most the gate's line, booted from its UF2
# file, the echo, frame 0 and the timing, the frame log, and core 1
# asleep at least 90 % of the cycles after its launch.
asy=$dir/async/two_cores_async.gyr
for part in rp2350 rp2040; do
	if ! (cd "$tmp" && "$gyr" build "$asy" --target "$part" -o "$tmp/async.uf2") >"$tmp/build.txt" 2>&1; then
		cp "$tmp/build.txt" "$tmp/out"
		bad "$part: the gate with an async core 1 does not build"
		continue
	fi
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/build.txt")
	[ "$part" = rp2040 ] && n=$((n - 256))
	cores=$(awk '$1 == "core" { printf "%score %s %s", s, $2, $4; s = ", " } $1 == "shared" { printf ", shared %s", $3 }' "$tmp/build.txt")
	sh "$root/test/sim_shift.sh" "$([ "$part" = rp2350 ] && echo 63168 || echo 0)" <"$tmp/gate0.sim" >"$tmp/gate.sim"
	"$gyr" sim "$tmp/async.uf2" "$tmp/gate.sim" >"$tmp/sim.txt" 2>&1
	rc=$?
	cp "$tmp/sim.txt" "$tmp/out"
	if [ "$rc" -eq 0 ] && grep -q '^expect    3 met$' "$tmp/sim.txt" && [ -n "$n" ] && [ "$n" -le "$(lim gate)" ] &&
		awk 'BEGIN { k = 0 } $1 == "log" && $3 == "info" && $4 == "frame" { if ($5 != k) exit 1; k++ } END { exit k < 4 }' "$tmp/sim.txt" &&
		awk -v part="$part" -v n="$n" -v cores="$cores" '
		$1 == "time" { total = $2; asleep0 = $8 }
		$1 == "core" && $2 == "1" { asleep1 = $5 }
		$1 == "sio" && $3 == "1" && $4 == "launched" { launch = $6 }
		END {
			c = total - launch
			printf "ok    %s: the gate with an async core 1 is %d bytes (%s); the echo, frame 0, the frame log; core 1 asleep %.1f %% of the cycles after its launch, core 0 %.1f %% of all\n", part, n, cores, 100 * asleep1 / c, 100 * asleep0 / total
			exit asleep1 / c < 0.9
		}' "$tmp/sim.txt"; then
		:
	else
		bad "$part: the gate with an async core 1"
	fi
done

# 3. The IR of the two builds, constants out: core 1's program (the
# driver and the example's loop) the same but for the RP2350's pad
# isolation, and every function of the image that differs beyond
# constants one of the HAL's that the manifests make differ (docs/drivers.md
# §9.5): the full executor's round and the uart's handler (an atomic swap:
# ldrex/strex on ARMv8-M Main, masked on ARMv6-M), the timer's alarm
# (TIMER against TIMER0) and the manifests' clock_init; and the RP2350's
# system_reset, the part's reset its manifest alone states (docs/manifest.md
# §20.4).
for part in rp2040 rp2350; do
	(cd "$tmp" && "$gyr" ir "$ex" --target "$part") >"$tmp/ir_$part.txt" 2>&1 || { cp "$tmp/ir_$part.txt" "$tmp/out"; bad "gyr ir for the $part"; }
	awk -f "$dir/ir.awk" "$tmp/ir_$part.txt" >"$tmp/n_$part.txt"
done
awk -F '\t' 'NR == FNR { a[$1] = a[$1] "\n" $2; if (!($1 in seen)) { seen[$1] = 1; order[n++] = $1 } next }
{ b[$1] = b[$1] "\n" $2; if (!($1 in seen)) { seen[$1] = 1; order[n++] = $1 } }
END {
	for (i = 0; i < n; i++) {
		f = order[i]
		if (!(f in a)) w = "rp2350"
		else if (!(f in b)) w = "rp2040"
		else if (a[f] == b[f]) w = "same"
		else w = "differs"
		printf "%s %s\n", w, f
	}
}' "$tmp/n_rp2040.txt" "$tmp/n_rp2350.txt" >"$tmp/fns.txt"
grep '^core\.1	' "$tmp/n_rp2040.txt" | cut -f2 >"$tmp/c40"
grep '^core\.1	' "$tmp/n_rp2350.txt" | cut -f2 >"$tmp/c50"
diff "$tmp/c40" "$tmp/c50" | grep '^[<>]' >"$tmp/out"
if [ -s "$tmp/c40" ] && ! grep -v '^>   store\.io PADS_BANK0_GPIO[0-9]*, N$' "$tmp/out" >/dev/null; then
	ok "core 1's program on both parts: the same but for constants and $(grep -c . "$tmp/out") pad isolation store(s) on the RP2350"
else
	bad "core 1's program differs between the parts beyond constants and the pad isolation"
fi
others=$(awk '$1 == "same" { next } $2 == "core.1" { next }
	$1 == "differs" && ($2 == "exec.full.run" || $2 == "hal.devices.PART.clock_init" || $2 == "exec.event.alarm" ||
		$2 == "hal.timer.tick.alarm" || $2 == "hal.uart.irq.received") { next }
	$1 == "rp2350" && $2 == "hal.devices.PART.system_reset" { next } { print }' "$tmp/fns.txt")
if [ -z "$others" ]; then
	ok "the image's functions on both parts: $(grep -c '^same' "$tmp/fns.txt") the same but for constants, $(grep -c '^differs' "$tmp/fns.txt") differing ($(awk '$1 == "differs" { printf "%s%s", s, $2; s = ", " }' "$tmp/fns.txt"))"
else
	echo "$others" >"$tmp/out"
	bad "functions that differ between the parts beyond what the manifests make differ"
fi

# 4. check_ws2812.sh.
chk=$root/test/hw/check_ws2812.sh
expect() {
	want=$1 name=$2
	shift 2
	"$@" >"$tmp/out" 2>&1
	got=$?
	if [ "$got" -eq "$want" ]; then ok "$name"; else bad "$name (exit $got, not $want)"; fi
}
simlog=$root/test/hw/rp2350/ws2812.sim.log
expect 0 "check_ws2812.sh: the simulator's ten minutes (test/hw/rp2350/ws2812.sim.log)" sh "$chk" "$simlog"
for b in rp2350 rp2040; do
	[ -f "$root/test/hw/$b/ws2812.log" ] &&
		expect 0 "check_ws2812.sh: the board's test/hw/$b/ws2812.log" sh "$chk" -P "$b" "$root/test/hw/$b/ws2812.log"
done
awk '!/^#/ && $4 == 1000 { next } { print }' "$simlog" >"$tmp/lost.log"
expect 1 "check_ws2812.sh refuses a lost record" sh "$chk" "$tmp/lost.log"
grep -q "frame number missing, the first 1000" "$tmp/out" || bad "check_ws2812.sh names the lost frame"
awk '!/^#/ && $4 >= 2000 { printf "%s info  frame %d\n", $1, $4 - 2000; next } { print }' "$simlog" >"$tmp/restart.log"
expect 1 "check_ws2812.sh refuses a restart" sh "$chk" "$tmp/restart.log"
awk '!/^#/ { printf "%.6f info  frame %d\n", $1 * 1.003, $4; next } { print }' "$simlog" >"$tmp/slow.log"
expect 1 "check_ws2812.sh refuses a strip 0.3 % slow" sh "$chk" "$tmp/slow.log"
awk '!/^#/ && $4 >= 3000 { printf "%.6f info  frame %d\n", $1 + 0.5, $4; next } { print }' "$simlog" >"$tmp/stall.log"
expect 1 "check_ws2812.sh refuses a stall of 500 ms" sh "$chk" -t 2000 "$tmp/stall.log"
expect 1 "check_ws2812.sh refuses a short log" sh "$chk" -m 700 "$simlog"
expect 2 "check_ws2812.sh: bad usage" sh "$chk" -P rp9999 "$simlog"
expect 2 "check_ws2812.sh: no log" sh "$chk" "$tmp/none.log"

[ "$fail" -eq 0 ] && echo "ws2812: the timelines, the gate on both parts, the IR and the checker"
exit "$fail"
