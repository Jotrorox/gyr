#!/bin/sh
# Phase 2 task 43's hardware steps (test/hw/README.md, docs/flash.md §10,
# §11, docs/debug.md §12): a Pico 2 wired to a CMSIS-DAP probe (the
# Raspberry Pi Debug Probe, or a Pico running debugprobe) with a CMSIS-DAP
# v1 HID interface, on Linux. In turn:
#
#  1. flash and verify the gate, the ws2812 example (GATE below), through
#     the probe, no BOOTSEL; then flash it again: every sector read back
#     must already hold the image (nothing is erased);
#  2. the wrong-part refusal: the same program built for the other part
#     must be refused, naming both, with nothing written;
#  3. --monitor over the probe's CDC UART bridge (the Pico 2's GPIO4,
#     UART1 TX, wired to the probe's UART RX): the gate's frame logs, a
#     frame every 16 ms, for 30 s;
#  4. mote debug's gdb server in front of the probe: gdb breaks at LINE by
#     file and line and must stop at the address the line table gives.
#
# Each step that passes appends what was printed to
# test/hw/rp2350/probe.board.log. Not part of the suite: test/dap.sh does
# all of it against the fake probe and part. Nothing here is faked.
#
# usage: test/hw/rp2350/probe.sh [-p PART] [-P PROBE] [-s STEPS]
#        PART: rp2350 (default; rp2040 for a Pico), PROBE: the hidraw node
#        (default: found in /sys/class/hidraw), STEPS: e.g. 124 (default 1234)
#        (MOTE: the mote binary, default ./mote; MOTE_GDB: the gdb for step 4)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
GATE=std/drivers/ws2812/examples/two_cores.mt LINE=two_cores.mt:58
part=rp2350 probe= steps=1234
while getopts p:P:s: o; do
	case $o in
	p) part=$OPTARG ;;
	P) probe=$OPTARG ;;
	s) steps=$OPTARG ;;
	*) echo "usage: $0 [-p PART] [-P PROBE] [-s STEPS]" >&2; exit 2 ;;
	esac
done
other=rp2040
[ "$part" = rp2040 ] && other=rp2350
pflag=
[ -n "$probe" ] && pflag="--probe $probe"
log=$here/probe.board.log
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hw-probe.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
logged() {
	{
		echo "=== $(date -u '+%Y-%m-%dT%H:%M:%SZ') $part: $1"
		cat "$tmp/out"
	} >>"$log"
	echo "probe.sh: $1; appended to $log"
}
case $steps in *1*)
	# shellcheck disable=SC2086
	(cd "$root" && "$mote" flash "$GATE" --target "$part" --programmer cmsis-dap $pflag -o "$tmp/gate.uf2") \
		>"$tmp/out" 2>&1
	rc=$?
	cat "$tmp/out"
	cat <<'EOF'

You should see: the probe named (vendor, product, serial, CMSIS-DAP
version), the part (DPIDR, TARGETID, CPUID, boot ROM version), "reset and
halted at its reset vector", the boot ROM's function addresses, the
sectors that differ, "erased and programmed", "verified N bytes ... by
reading them back", "reset: the ... runs the image" — and the board
running the gate (a rainbow turning along its WS2812 strip on GPIO16, if
one is wired: test/hw/README.md).
EOF
	if [ $rc -eq 0 ] && grep -q "by reading them back" "$tmp/out"; then
		# shellcheck disable=SC2086
		(cd "$root" && "$mote" flash "$GATE" --target "$part" --programmer cmsis-dap $pflag \
			-o "$tmp/gate.uf2") >>"$tmp/out" 2>&1
		if grep -q ": 0 differ from the image" "$tmp/out"; then
			logged "step 1: flashed and verified through the probe; flashed again, every sector read back held the image"
		else
			echo "probe.sh: the second flash found sectors that differ:" >&2
			fail=1
		fi
	else
		echo "probe.sh: step 1 failed (a CMSIS-DAP v1 HID probe on Linux? see README.md)" >&2
		fail=1
	fi
	;;
esac
case $steps in *2*)
	# shellcheck disable=SC2086
	(cd "$root" && "$mote" flash "$GATE" --target "$other" --programmer cmsis-dap $pflag -o "$tmp/other.uf2") \
		>"$tmp/out" 2>&1
	rc=$?
	cat "$tmp/out"
	echo
	echo "You should see: the probe finds the $part (...), but the image is for the $other (...); nothing was written."
	if [ $rc -ne 0 ] && grep -q "the probe finds the $part (.*), but the image is for the $other (.*); nothing was written" \
		"$tmp/out"; then
		logged "step 2: an image for the $other refused by the $part, both named"
	else
		echo "probe.sh: step 2: no refusal naming both parts" >&2
		fail=1
	fi
	;;
esac
case $steps in *3*)
	echo "Step 3: the gate's frame logs over the probe's UART bridge for 30 s (GPIO4 -> the probe's UART RX, GND)."
	# shellcheck disable=SC2086
	(cd "$root" && "$mote" flash "$GATE" --target "$part" --programmer cmsis-dap $pflag -o "$tmp/gate.uf2" \
		--monitor --until 30s) >"$tmp/out" 2>&1
	tail -n 5 "$tmp/out"
	n=$(grep -c -E '^[0-9]+\.[0-9]{6} info  frame [0-9]+$' "$tmp/out")
	echo "You should see a frame log every 16 ms: $n in 30 s (about 1870)."
	if [ "$n" -ge 1500 ]; then
		logged "step 3: --monitor printed $n frame logs over the probe's CDC port in 30 s"
	else
		echo "probe.sh: step 3: $n frame logs" >&2
		fail=1
	fi
	;;
esac
case $steps in *4*)
	gdb=${MOTE_GDB:-}
	[ -n "$gdb" ] || for c in gdb-multiarch arm-none-eabi-gdb; do
		command -v "$c" >/dev/null 2>&1 && { gdb=$c; break; }
	done
	addr=$("$mote" debug --dump "$tmp/gate.elf" --line "$LINE" | sed -n '1s/^[^ ]* \(0x[0-9a-f]*\) in .*/\1/p')
	if [ -z "$gdb" ] || [ -z "$addr" ]; then
		echo "probe.sh: step 4 needs gdb (gdb-multiarch, arm-none-eabi-gdb or MOTE_GDB) and step 1's gate.elf" >&2
		fail=1
	else
		# shellcheck disable=SC2086
		"$mote" debug --gdb 0 $pflag 2>"$tmp/server" &
		spid=$!
		port=
		for _ in 1 2 3 4 5 6 7 8 9 10; do
			port=$(sed -n 's/^gdb: listening on localhost:\([0-9]*\)$/\1/p' "$tmp/server")
			[ -n "$port" ] && break
			sleep 1
		done
		(cd "$root/std/drivers/ws2812/examples" && "$gdb" -batch -nx -ex "set confirm off" -ex "file $tmp/gate.elf" \
			-ex "target extended-remote localhost:$port" -ex "break $LINE" -ex continue \
			-ex 'info line *$pc' -ex bt -ex detach) >"$tmp/out" 2>&1 </dev/null
		wait "$spid"
		cat "$tmp/server" "$tmp/out"
		echo "You should see gdb stop at $LINE, at $addr."
		if grep -q "Line ${LINE#*:} of \".*${LINE%:*}\" starts at address $addr" "$tmp/out"; then
			logged "step 4: gdb stopped at $LINE ($addr) through mote debug's probe server"
		else
			echo "probe.sh: step 4: gdb did not stop at $LINE ($addr)" >&2
			fail=1
		fi
	fi
	;;
esac
exit $fail
