#!/bin/sh
# The UART echo on a Raspberry Pi Pico 2 or Pico, flashed by copy and
# checked over a serial port (Phase 2 task 29's hardware step;
# test/hw/README.md, docs/hw.md §13): builds test/hw/echo_host with cc,
# flashes test/hw/echo for the part (mote flash: the UF2 file copied to the
# boot ROM's drive, which must be mounted: hold BOOTSEL while plugging the
# board in), then echo_host run sends the known byte sequence to UART0
# (GPIO1) through the serial port at 115200 baud 8N1, timestamps the echo
# (GPIO0) and writes test/hw/PART/echo.board.log, which
# test/hw/check_echo.sh checks as it checks the simulator's
# test/hw/PART/echo.sim.log. Exits with the checker's status: 0 the echo
# passed, 1 it did not (the log is kept either way: a difference from the
# simulator is a simulator bug, and the log is its evidence), 2 bad usage
# or a step before the check failed.
#
# usage: test/hw/echo.sh [-P PART] [-p PORT] [-l LOG] [-n]
#        -P PART  rp2350 (the Pico 2, default), rp2350-riscv (its Hazard3
#                 cores, docs/hw.md §17) or rp2040 (the Pico)
#        -p PORT  the serial port (default MOTE_PORT, else /dev/ttyACM0)
#        -l LOG   the log (default test/hw/PART/echo.board.log)
#        -n       do not flash: the echo is on the board already
#        (MOTE: the mote binary, default ./mote; CC: the C compiler, default cc)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mote=${MOTE:-$root/mote}
part=rp2350
port=${MOTE_PORT:-/dev/ttyACM0}
log=
flash=1
usage="usage: test/hw/echo.sh [-P rp2350|rp2350-riscv|rp2040] [-p PORT] [-l LOG] [-n]"
while getopts P:p:l:n o; do
	case $o in
	P) part=$OPTARG ;;
	p) port=$OPTARG ;;
	l) log=$OPTARG ;;
	n) flash=0 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
case $part in
rp2350) board="the Pico 2 (rp2350)" ;;
rp2040) board="the Pico (rp2040)" ;;
rp2350-riscv) board="the Pico 2 in RISC-V mode (rp2350-riscv)" ;;
*) echo "echo.sh: no part '$part' (rp2350, rp2350-riscv or rp2040)" >&2; exit 2 ;;
esac
[ -n "$log" ] || log=$here/$part/echo.board.log
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hw-echo.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
${CC:-cc} -std=c11 -O2 -o "$tmp/echo_host" "$here/echo_host.c" || {
	echo "echo.sh: cannot build test/hw/echo_host.c" >&2
	exit 2
}
if [ "$flash" -eq 1 ]; then
	if ! (cd "$tmp" && "$mote" flash "$root/test/hw/echo" --target "$part") >"$tmp/out" 2>&1; then
		cat "$tmp/out"
		echo "echo.sh: mote flash failed (is $board in BOOTSEL mode, its drive mounted?)" >&2
		exit 2
	fi
	cat "$tmp/out"
	sleep 1   # the boot ROM reboots into the image
fi
echo "echo.sh: sending the sequence to $board on $port (115200 baud 8N1) ..."
rel=${log#"$root"/}
"$tmp/echo_host" run -p "$port" -o "$log" -L "$rel: $board, test/hw/echo" || {
	echo "echo.sh: the run did not finish (the port?)" >&2
	exit 2
}
sh "$here/check_echo.sh" "$log"
status=$?
if [ "$status" -eq 0 ]; then
	echo "echo.sh: the echo passed; the log is $log (commit it: test/hw/README.md)"
else
	echo "echo.sh: the echo FAILED; the log is $log: compare it with test/hw/$part/echo.sim.log (a difference is a simulator bug, docs/hw.md §13)"
fi
exit "$status"
