#!/bin/sh
# The Phase 2 gate's first rehearsal (docs/exec.md §13.1): the project
# test/rp2040/gate — a data stack in [memory] data, the ws2812 `program`
# lowered by the PIO engine, async fn main on the micro executor and a
# deferred log on UART0 — built as the part image gate.uf2 (the W25Q080
# second stage in front), booted from it in the simulator through the boot
# ROM's start, and flashed by copy (--dry-run) from the project directory
# to a fake BOOTSEL drive; and its analyses. Each command's output is
# compared with test/rp2040/gate/expected/NAME.txt (UPDATE=1 rewrites
# them); the run must also show the second stage's start, PIO0_IRQ_0
# taken (main's pushes waited on the full FIFO, asleep in WFI) and the
# frames logged. The case src/main.gyr locks plain `gyr size`.
#
# usage: test/rp2040/gate.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
exp=$root/test/rp2040/gate/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-gate.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0

# lock NAME CMD...: CMD's stdout, stderr and exit code, run in test/,
# against expected/NAME.txt
lock() {
	name=$1
	shift
	(cd "$root/test" && "$gyr" "$@") >"$tmp/$name.out" 2>"$tmp/$name.err" </dev/null
	code=$?
	{
		cat "$tmp/$name.out"
		if [ -s "$tmp/$name.err" ]; then
			echo "--- stderr"
			sed "s|$tmp|TMP|g" "$tmp/$name.err"
		fi
		echo "--- exit $code"
	} >"$tmp/$name.txt"
	if [ "${UPDATE:-0}" = 1 ]; then
		mkdir -p "$exp"
		cmp -s "$tmp/$name.txt" "$exp/$name.txt" || { cp "$tmp/$name.txt" "$exp/$name.txt"; echo "UPDATED $name"; }
	elif ! cmp -s "$tmp/$name.txt" "$exp/$name.txt"; then
		echo "gate.sh: gyr $* differs from expected/$name.txt:"
		diff "$exp/$name.txt" "$tmp/$name.txt" | head -40
		fail=1
	fi
}

lock build build rp2040/gate -o "$tmp/gate.uf2"
lock sim sim "$tmp/gate.uf2" --until 70ms
lock flash flash --dry-run --drive flash/uf2drive rp2040/gate
lock stack stack rp2040/gate
lock timing timing rp2040/gate
lock stacks size --stacks rp2040/gate
lock tasks size --tasks rp2040/gate

s=$tmp/sim.txt
grep -q "^boot      the boot ROM's start: the second stage's CRC-32 0x" "$s" ||
	{ echo "gate.sh: gate.uf2 did not start through its second stage"; fail=1; }
grep -q "^XIP_SSI   XIP quad I/O 0xEB" "$s" || { echo "gate.sh: the second stage left no quad I/O XIP"; fail=1; }
irqs=$(awk '$1 == "exception" { print $4 }' "$s")
alarms=$(awk '$1 == "timer" { print $5 }' "$s")
[ -n "$irqs" ] && [ -n "$alarms" ] && [ $((irqs - alarms)) -gt 0 ] ||
	{ echo "gate.sh: PIO0_IRQ_0 never taken ($irqs exceptions, $alarms alarms)"; fail=1; }
grep -q "^log .* info  frame 15: 16 pixels$" "$s" || { echo "gate.sh: no log of frame 15"; fail=1; }
flash=$(awk 'NR == 1 { print $2 }' "$tmp/build.txt")
[ "$fail" -eq 0 ] && echo "gate.sh: gate.uf2 $flash bytes of flash (256 of them the second stage), booted through it; $((irqs - alarms)) waits on PIO0_IRQ_0"
[ "$fail" -eq 0 ]
