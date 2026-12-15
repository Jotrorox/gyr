#!/bin/sh
# Phase 1's programs and the Phase 2 gate on the RP2350 (docs/thumb.md
# §13, docs/sim_rp2.md §12): every program of test/rp2040 but hook.gyr
# (whose script names RP2040 addresses) built with --target rp2350 and
# run by its own .run.sim, its times moved 63.168 ms later
# (test/sim_shift.sh: the RP2350 starts main that much later, its
# crystal's 64 ms start-up, docs/hw.md §15.4) and its expectations
# otherwise unchanged (the shared HAL with the RP2350's constants and
# hooks; its clocks at 150 MHz keep the microsecond times); the gate project test/rp2040/gate built for the
# RP2350 as gate.uf2, booted from it through the boot ROM's IMAGE_DEF
# check, its frames logged and its pushes waiting on PIO0_IRQ_0; and the
# gate's numbers, the lines of bench/gates.txt: blink (test/hw/rp2350/blink,
# the program flashed on the Pico 2) at most 400 bytes, the UART echo
# (test/hw/echo, docs/hw.md §13) at most 900, the rehearsal at most 4 KB;
# and the rehearsal on the full executor (--exec full) on both parts, at
# most 4 KB without the RP2040's second stage, its frame 15 logged. The
# Phase 2 gate itself, std/drivers/ws2812/examples/two_cores.gyr (task 42,
# docs/hw.md §14), at most its line (4 KB) on both parts, a line per core
# (test/drivers/ws2812/run.sh runs it).
#
# usage: test/rp2350/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-rp2350.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0
cd "$root/test/rp2040" || exit 2
for s in *.run.sim; do
	p=${s%.run.sim}
	[ "$p" = hook ] && continue
	sh "$root/test/sim_shift.sh" 63168 <"$s" >"$tmp/$s"
	out=$("$gyr" sim "$p.gyr" "$tmp/$s" --target rp2350 2>&1)
	rc=$?
	ran=$((ran + 1))
	if [ "$rc" -ne 0 ] || ! printf '%s\n' "$out" | grep -q '^expect .* met$'; then
		echo "rp2350: FAIL $p.gyr with $s (exit $rc)"
		printf '%s\n' "$out" | grep 'error\|^expect' | head -n 6 | sed 's/^/      /'
		fail=1
	fi
done

# size PROG LIMIT: the flash of PROG's image for the RP2350, at most LIMIT
size() {
	n=$("$gyr" build "$1" --target rp2350 -o "$tmp/size.uf2" 2>&1 | awk 'NR == 1 && $1 == "flash" { print $2 }')
	if [ -z "$n" ] || [ "$n" -gt "$2" ]; then
		echo "rp2350: $1 is ${n:-no} bytes of flash, over $2"
		fail=1
	fi
	printf '%s' "$n"
}
# lim NAME: the gate's line in bench/gates.txt (the one place of the numbers)
lim() { awk -v n="$1" '$1 == n { print $2 }' "$root/bench/gates.txt"; }
blink=$(size ../hw/rp2350/blink "$(lim blink)")
echo=$(size ../hw/echo "$(lim echo)")

cd "$root/test" || exit 2
"$gyr" build rp2040/gate --target rp2350 -o "$tmp/gate.uf2" >"$tmp/build.txt" 2>&1 || {
	echo "rp2350: the gate does not build:"
	cat "$tmp/build.txt"
	fail=1
}
gate=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/build.txt")
if [ -z "$gate" ] || [ "$gate" -gt "$(lim rehearsal)" ]; then
	echo "rp2350: the rehearsal is ${gate:-no} bytes of flash, over $(lim rehearsal)"
	fail=1
fi
# 134 ms: 70 ms from main's start, 64 ms after reset (the crystal, docs/hw.md §15.4)
"$gyr" sim "$tmp/gate.uf2" --until 134ms >"$tmp/sim.txt" 2>&1 || { echo "rp2350: the gate's run failed"; fail=1; }
s=$tmp/sim.txt
grep -q "^boot      the boot ROM's start: the IMAGE_DEF at 0x100000" "$s" ||
	{ echo "rp2350: gate.uf2 did not start through its IMAGE_DEF"; fail=1; }
irqs=$(awk '$1 == "exception" { print $4 }' "$s")
alarms=$(awk '$1 == "timer" && $2 == "TIMER0:" { print $6 }' "$s")
[ -n "$irqs" ] && [ -n "$alarms" ] && [ $((irqs - alarms)) -gt 0 ] ||
	{ echo "rp2350: PIO0_IRQ_0 never taken ($irqs exceptions, $alarms alarms)"; fail=1; }
grep -q "^log .* info  frame 15: 16 pixels$" "$s" || { echo "rp2350: no log of the gate's frame 15"; fail=1; }

# The gate on the full executor (the parts' default, docs/exec.md §14.1;
# the project keeps the micro one) on both parts: at most 4 KB without the
# RP2040's 256-byte second stage, and its frame 15 logged in the run.
full=
for part in rp2040 rp2350; do
	if ! "$gyr" build rp2040/gate --target "$part" --exec full -o "$tmp/full.uf2" >"$tmp/full.txt" 2>&1; then
		echo "rp2350: the gate does not build on the full executor for the $part:"
		cat "$tmp/full.txt"
		fail=1
		continue
	fi
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/full.txt")
	[ "$part" = rp2040 ] && n=$((n - 256))
	if [ "$n" -gt "$(lim rehearsal)" ]; then
		echo "rp2350: the gate on the full executor is $n bytes on the $part, over $(lim rehearsal)"
		fail=1
	fi
	late=0   # ms more on the RP2350, which starts main 64 ms after reset
	[ "$part" != rp2350 ] || late=64
	"$gyr" sim "$tmp/full.uf2" --until "$((70 + late))ms" >"$tmp/full.sim" 2>&1 &&
		grep -q "^log .* info  frame 15: 16 pixels$" "$tmp/full.sim" ||
		{ echo "rp2350: the gate on the full executor did not log frame 15 on the $part"; fail=1; }
	full="$full $part $n"
done

# The gate's rehearsal on two cores (docs/cores.md §10): test/rp2350/
# two_cores, the concept's two-core example, at most its line of
# bench/gates.txt (4 KB) on the RP2350
# (and on the RP2040 without its second stage); in the simulator for 60 ms
# with "Gyr\n" on UART0's RX at 20 ms (the RP2040 boots through its
# second stage for 11 ms): the echo on its TX (core 0's console task)
# and on GPIO16 the frames core 1 pushes into the ws2812 program (PIO),
# each the rainbow at hue 3k, every high within 8 ns of 375 or 875 ns,
# every bit 1250 ns (ws2812.awk over the VCD); each core's flash, RAM and
# stack printed.
printf 'until 60ms\nat 20ms: uart GPIO1 115200 "Gyr\\n"\nuart GPIO0 115200\nexpect uart GPIO0 "Gyr\\n"\n' >"$tmp/tc0.sim"
two=
for part in rp2350 rp2040; do
	# moved 63.168 ms on the RP2350 (its crystal's start-up, docs/hw.md §15.4)
	sh "$root/test/sim_shift.sh" "$([ "$part" = rp2350 ] && echo 63168 || echo 0)" <"$tmp/tc0.sim" >"$tmp/tc.sim"
	if ! "$gyr" build rp2350/two_cores --target "$part" -o "$tmp/tc.uf2" >"$tmp/tc.txt" 2>&1; then
		echo "rp2350: the two-core rehearsal does not build for the $part:"
		cat "$tmp/tc.txt"
		fail=1
		continue
	fi
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/tc.txt")
	[ "$part" = rp2040 ] && n=$((n - 256))
	if [ "$n" -gt "$(lim two_cores)" ]; then
		echo "rp2350: the two-core rehearsal is $n bytes on the $part, over $(lim two_cores)"
		fail=1
	fi
	per=$(awk '$1 == "core" { printf " core %s %s", $2, $4 } $1 == "shared" { printf " shared %s", $3 }' "$tmp/tc.txt")
	if ! "$gyr" sim "$tmp/tc.uf2" "$tmp/tc.sim" --vcd "$tmp/tc.vcd" >"$tmp/tc.out" 2>&1 ||
		! grep -q '^expect    1 met$' "$tmp/tc.out"; then
		echo "rp2350: the two-core rehearsal's run on the $part failed:"
		tail -n 8 "$tmp/tc.out"
		fail=1
		continue
	fi
	awk -v name="two_cores ($part)" -f "$root/test/rp2350/ws2812.awk" "$tmp/tc.vcd" || fail=1
	two="$two $part $n bytes ($per)"
done

# The Phase 2 gate (task 42): the ws2812 driver's two-core example, at
# most its line on the RP2350, and on the RP2040 without its second stage.
ws=
for part in rp2350 rp2040; do
	if ! "$gyr" build "$root/std/drivers/ws2812/examples/two_cores.gyr" --target "$part" -o "$tmp/ws.uf2" \
		>"$tmp/ws.txt" 2>&1; then
		echo "rp2350: the gate does not build for the $part:"
		cat "$tmp/ws.txt"
		fail=1
		continue
	fi
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/ws.txt")
	[ "$part" = rp2040 ] && n=$((n - 256))
	if [ "$n" -gt "$(lim gate)" ]; then
		echo "rp2350: the gate is $n bytes on the $part, over $(lim gate)"
		fail=1
	fi
	per=$(awk '$1 == "core" { printf " core %s %s", $2, $4 } $1 == "shared" { printf " shared %s", $3 }' "$tmp/ws.txt")
	ws="$ws $part $n bytes ($per)"
done

[ "$fail" -eq 0 ] && echo "rp2350: $ran programs of test/rp2040 ran with their scripts;" \
	"blink $blink bytes, echo $echo, the rehearsal $gate (booted through its IMAGE_DEF," \
	"$((irqs - alarms)) waits on PIO0_IRQ_0); on the full executor:$full bytes;" \
	"two cores:$two; the gate:$ws"
[ "$fail" -eq 0 ]
