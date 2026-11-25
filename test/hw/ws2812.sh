#!/bin/sh
# The Phase 2 gate on a board (task 42's hardware step; test/hw/README.md,
# docs/hw.md §14): std/drivers/ws2812/examples/two_cores.mt on a Pico 2
# (or a Pico), a WS2812 strip of 16 LEDs on GPIO16, the frame log on UART1
# (GPIO4, 115200 baud) read by a serial port.
#
#   1. builds the example for the part and flashes it, by copy to the boot
#      ROM's drive (hold BOOTSEL while plugging the board in) or with -d
#      through a CMSIS-DAP probe (docs/flash.md §10);
#   2. says what the LEDs must show;
#   3. records the frame log for ten minutes (mote flash --monitor with
#      the image's log table, -T seconds) into test/hw/PART/ws2812.log;
#   4. checks it with test/hw/check_ws2812.sh and exits with its status
#      (the log is kept either way: a difference from the simulator's
#      test/hw/rp2350/ws2812.sim.log is a simulator bug, and the log is its
#      evidence), 2 for bad usage or a step before the check that failed.
#
# --dry-run does it without a board, as the suite does (test/hw/pico.sh
# --dry-run, run by test/hw_pico.sh): the copy goes to a fake BOOTSEL drive
# (MOTE_DRIVE, made here unless pico.sh made it), the frame log comes from
# the simulator (mote sim --log, -T simulated seconds, 0.3 by default: the
# RP2350 starts 64 ms after reset, its crystal's start-up, docs/hw.md §15.4),
# checked with -m of 0.15 s (600 from -T 600 on), and nothing is written
# under test/hw but a -l LOG given. The simulator's ten minutes,
# test/hw/rp2350/ws2812.sim.log, are (601 s: ten minutes of frames after
# the RP2350's 64 ms start-up)
#     sh test/hw/ws2812.sh --dry-run -T 601 -l test/hw/rp2350/ws2812.sim.log
# (docs/hw.md §14.4: hours of the simulator, not in the suite).
#
# usage: test/hw/ws2812.sh [--dry-run] [-P PART] [-p PORT] [-l LOG] [-T SECONDS] [-d] [-n]
#        -P PART     rp2350 (the Pico 2, default), rp2350-riscv (its Hazard3
#                    cores, docs/hw.md §17) or rp2040 (the Pico)
#        -p PORT     the serial port on GPIO4 (default MOTE_PORT, else /dev/ttyACM0;
#                    a debug probe's UART bridge is a ttyACM port too)
#        -l LOG      the log (default test/hw/PART/ws2812.log)
#        -T SECONDS  how long to record (default 610: ten minutes and the start)
#        -d          flash through a CMSIS-DAP probe (--programmer cmsis-dap)
#        -n          do not flash: the example is on the board already
#        (MOTE: the mote binary, default ./mote)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mote=${MOTE:-$root/mote}
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
ex=$root/std/drivers/ws2812/examples/two_cores.mt
part=rp2350 port=${MOTE_PORT:-/dev/ttyACM0} log= secs= probe=0 flash=1 dry=0
usage="usage: test/hw/ws2812.sh [--dry-run] [-P PART] [-p PORT] [-l LOG] [-T SECONDS] [-d] [-n]"
if [ "${1:-}" = --dry-run ]; then
	dry=1
	shift
fi
while getopts P:p:l:T:dn o; do
	case $o in
	P) part=$OPTARG ;;
	p) port=$OPTARG ;;
	l) log=$OPTARG ;;
	T) secs=$OPTARG ;;
	d) probe=1 ;;
	n) flash=0 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
case $part in
rp2350) board="the Pico 2" id=RP2350 ;;
rp2040) board="the Pico" id=RPI-RP2 ;;
rp2350-riscv) board="the Pico 2 in RISC-V mode" id=RP2350 ;;
*) echo "ws2812.sh: no part '$part' (rp2350, rp2350-riscv or rp2040)" >&2; exit 2 ;;
esac
# the log as an absolute path: the simulator runs in $tmp (task 71: a
# relative -l, as docs/hw.md §14.4 gives it, failed after the 601 s run)
case $log in "" | /*) ;; *) log=$PWD/$log ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hw-ws2812.XXXXXX") || exit 2
boot=
trap '[ -n "$boot" ] && kill "$boot" 2>/dev/null; rm -rf "$tmp"' EXIT
if [ "$dry" -eq 1 ]; then
	[ -n "$log" ] || log=$tmp/ws2812.log
	[ -n "$secs" ] || secs=0.3
	if [ -z "${MOTE_DRIVE:-}" ] || [ ! -d "$MOTE_DRIVE" ]; then
		# the boot ROM's drive, taken away once a whole UF2 file is on it
		export MOTE_DRIVE="$tmp/drive" MOTE_UF2_TIMEOUT_MS=10000
		mkdir -p "$MOTE_DRIVE"
		printf 'UF2 Bootloader v3.0\nModel: Raspberry Pi RP2\nBoard-ID: %s\n' "$id" >"$MOTE_DRIVE/INFO_UF2.TXT"
		(
			n=0 last=
			while [ "$n" -lt 400 ]; do
				f=$(ls "$MOTE_DRIVE"/*.uf2 2>/dev/null | head -n 1)
				if [ -n "$f" ]; then
					s=$(wc -c <"$f" | tr -d ' ')
					if [ "$s" = "$last" ] && [ $((s % 512)) -eq 0 ] && [ "$s" -gt 0 ]; then
						rm -rf "$MOTE_DRIVE"
						exit 0
					fi
					last=$s
				fi
				sleep 0.05
				n=$((n + 1))
			done
		) &
		boot=$!
	fi
	probe=0
	echo "ws2812.sh: a dry run: the drive is $MOTE_DRIVE, the frame log the simulator's ($secs s)"
fi
[ -n "$log" ] || log=$here/$part/ws2812.log
[ -n "$secs" ] || secs=610

# 1. The image, and the board.
if ! (cd "$tmp" && "$mote" build "$ex" --target "$part" -o "$tmp/two_cores.uf2") >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "ws2812.sh: the example does not build for the $part" >&2
	exit 2
fi
cat "$tmp/out"
if [ "$flash" -eq 1 ]; then
	prog=
	[ "$probe" -eq 1 ] && prog="--programmer cmsis-dap"
	[ "$dry" -eq 0 ] && [ "$probe" -eq 0 ] &&
		printf 'Hold BOOTSEL on %s while plugging it in, so that its %s drive mounts; then press Enter. ' "$board" "$id" &&
		read -r _
	# shellcheck disable=SC2086
	if ! (cd "$tmp" && "$mote" flash "$tmp/two_cores.uf2" --target "$part" $prog) >"$tmp/out" 2>&1; then
		cat "$tmp/out"
		echo "ws2812.sh: mote flash failed (BOOTSEL and its drive, or the probe: test/hw/README.md)" >&2
		exit 2
	fi
	cat "$tmp/out"
	[ -z "$boot" ] || wait "$boot"
	boot=
fi

# 2. What the strip shows.
cat <<EOF

$board runs the gate: the 16 LEDs on GPIO16 show a rainbow, red, green
and blue a third of the strip apart (each LED 16 steps further round the
colour wheel than the one before), and the rainbow turns: 3 steps a frame,
62.5 frames a second, once round the wheel (256 steps) in about 1.4 s. No
LED flickers or shows white. The console echoes every byte sent to UART0
(GPIO1 in, GPIO0 out) at 115200 baud; core 1 logs each frame on UART1
(GPIO4) at 115200 baud: recording $secs s of it.
EOF

# 3. The frame log.
if [ "$dry" -eq 1 ]; then
	(cd "$tmp" && "$mote" sim "$ex" --target "$part" --until "${secs}s" --log "$log") >"$tmp/out" 2>&1 || {
		cat "$tmp/out"
		echo "ws2812.sh: the simulator's run failed" >&2
		exit 2
	}
	min=0.15
	awk -v s="$secs" 'BEGIN { exit !(s >= 600) }' && min=600
else
	"$mote" flash --monitor "$tmp/two_cores.fmt" --port "$port" --until "${secs}s" >"$log" 2>"$tmp/err"
	[ -s "$log" ] || { cat "$tmp/err"; echo "ws2812.sh: nothing from $port (GPIO4 to its RX, GND to GND?)" >&2; exit 2; }
	min=600
fi
tail -n 3 "$log"

# 4. The check.
sh "$here/check_ws2812.sh" -P "$part" -m "$min" "$log"
status=$?
if [ "$dry" -eq 1 ]; then
	echo "ws2812.sh: a dry run: the log is the simulator's, not the board's"
elif [ "$status" -eq 0 ]; then
	echo "Commit the board's log: git add ${log#"$root"/}"
	echo "(test/drivers/ws2812/run.sh checks it from then on; add \"$part\" to [hardware] tested_on"
	echo "in std/drivers/ws2812/mote.toml when the LEDs showed what is said above.)"
else
	echo "ws2812.sh: the log did not pass; $log holds what the board sent"
fi
exit "$status"
