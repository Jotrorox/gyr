#!/bin/sh
# gdb stops at a source line on a real Pico 2 (Phase 2 task 45's hardware
# step; test/hw/README.md, docs/debug.md §10): builds the gate, the ws2812
# example (GATE and LINE below: a line of core 0's animate task), and runs gdb
# through the gdb server of a debug probe — OpenOCD with a Raspberry Pi
# Debug Probe, or gyr's own `gyr debug --gdb PORT` (task 43; -t
# localhost:PORT, as test/hw/rp2350/probe.sh's step 4 does) — loading the
# image, breaking at FILE:LINE by name, continuing,
# and checking that the core stopped at the address the ELF file's line
# table gives for it. A pass appends gdb's transcript to
# test/hw/rp2350/gdb.board.log. Not part of the suite (test/debug.sh does
# the same against gyr sim --gdb).
#
# Start the gdb server first, e.g.
#     openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000"
#
# usage: test/hw/rp2350/gdb.sh [-p PART] [-t HOST:PORT]
#        (GYR: the gyr binary, default build/gyr; GYR_GDB: the gdb, default
#        gdb-multiarch or arm-none-eabi-gdb; -t: the gdb server, default localhost:3333)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
GATE=$root/std/drivers/ws2812/examples/two_cores.gyr LINE=two_cores.gyr:58
part=rp2350 target=localhost:3333
while getopts p:t: o; do
	case $o in
	p) part=$OPTARG ;;
	t) target=$OPTARG ;;
	*) echo "usage: $0 [-p PART] [-t HOST:PORT]" >&2; exit 2 ;;
	esac
done
gdb=${GYR_GDB:-}
[ -n "$gdb" ] || for c in gdb-multiarch arm-none-eabi-gdb; do
	command -v "$c" >/dev/null 2>&1 && { gdb=$c; break; }
done
[ -n "$gdb" ] || { echo "gdb.sh: no gdb (gdb-multiarch, arm-none-eabi-gdb, GYR_GDB)" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hw-gdb.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
(cd "$tmp" && "$gyr" build "$GATE" --target "$part" -o "$tmp/gate.uf2") || exit 1
addr=$("$gyr" debug --dump "$tmp/gate.elf" --line "$LINE" | sed -n '1s/^[^ ]* \(0x[0-9a-f]*\) in .*/\1/p')
[ -n "$addr" ] || { echo "gdb.sh: no address for $LINE" >&2; exit 1; }
(cd "$root/test" && "$gdb" -batch -nx -ex "set confirm off" -ex "file $tmp/gate.elf" \
	-ex "target extended-remote $target" -ex "monitor reset halt" -ex load \
	-ex "monitor reset halt" -ex "break $LINE" -ex continue -ex 'info line *$pc' -ex bt \
	-ex "detach") >"$tmp/gdb.out" 2>&1 </dev/null
cat "$tmp/gdb.out"
if grep -q "Line ${LINE#*:} of \".*${LINE%:*}\" starts at address $addr" "$tmp/gdb.out"; then
	{
		echo "=== $(date -u '+%Y-%m-%dT%H:%M:%SZ') $part, $gdb through $target: stopped at $LINE ($addr)"
		cat "$tmp/gdb.out"
	} >>"$here/gdb.board.log"
	echo "gdb.sh: stopped at $LINE ($addr); appended to $here/gdb.board.log"
else
	echo "gdb.sh: gdb did not stop at $LINE ($addr)" >&2
	exit 1
fi
