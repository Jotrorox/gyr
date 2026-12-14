#!/bin/sh
# The accelerated traits' self-test on an ESP32-C3 SuperMini (docs/accel.md
# §9; the checks: test/hw/esp32c3/accel/src/main.gyr): the SHA and AES
# accelerators against FIPS 180-4, FIPS 197, SP 800-38A and the software,
# and the RNG, on silicon. It is what checks the engines' byte order,
# START's bit, the clock and reset bits and RNG_DATA, which come from the
# TRM and ESP-IDF and have met only the simulator's models.
#
# On a board: gyr flash test/hw/esp32c3/accel through the ROM loader over
# the USB-Serial-JTAG port (-p), then the verdict. The program logs on
# UART0, GPIO21 at 115200 baud (the SuperMini's USB port is the USB-
# Serial-JTAG, which carries no Gyr log yet): with -s SERIAL, a USB-
# serial adapter's RX on GPIO21 (and GND), the deferred log is decoded by
# gyr flash --monitor for 10 s and must hold "accel: pass" and no FAIL;
# without -s, the person is asked whether the LED (GPIO8) is steadily on
# (a pass) or blinking (a failure). A pass is appended to
# test/hw/esp32c3/accel.board.log with the decoded lines or the answer.
# Flashing a Gyr program as an application image is task 56's image step
# (docs/esp.md §12): until it is merged, gyr flash refuses the project
# and this script stops there.
#
# --dry-run (the suite's path, test/esp.sh): no port is opened; the
# program is built and run on the simulator for 1.3 s (its passes come
# at 0.08 s and 1.08 s: a longer run only costs a sanitizer build minutes),
# whose decoded log (gyr sim --log, as the monitor prints it) must hold
# two "accel: pass" and no FAIL. What it logs says DRY RUN and never goes to the board log.
#
# usage: test/hw/esp32c3/accel.sh [-p PORT] [-s SERIAL] [-y] [-l LOG] [--dry-run]
#        (GYR: the gyr binary, default build/gyr; the port: -p, GYR_PORT, or
#        the only USB CDC port)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
log=
port=
serial=
yes=0
dry=0
while [ $# -gt 0 ]; do
	case $1 in
	-p) port=$2; shift ;;
	-s) serial=$2; shift ;;
	-l) log=$2; shift ;;
	-y) yes=1 ;;
	--dry-run) dry=1 ;;
	*) echo "usage: $0 [-p PORT] [-s SERIAL] [-y] [-l LOG] [--dry-run]" >&2; exit 2 ;;
	esac
	shift
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-accel.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
prog=$here/accel/src/main.gyr

# The verdict of a decoded log: two passes at least (the line comes every
# second), no failure.
verdict() {
	if grep -q "accel: FAIL" "$1"; then
		grep "accel: FAIL" "$1" | head -n 1
		return 1
	fi
	[ "$(grep -c "accel: pass" "$1")" -ge 2 ] || { echo "no two 'accel: pass' lines in the log"; return 1; }
	return 0
}

if [ "$dry" -eq 1 ]; then
	[ -n "$log" ] || log=/dev/null
	if ! "$gyr" build "$prog" -o "$tmp/accel.hex" >"$tmp/out" 2>&1; then
		cat "$tmp/out"
		echo "accel.sh: the self-test does not build" >&2
		exit 1
	fi
	cat "$tmp/out"
	if ! "$gyr" sim "$prog" --until 1300ms --log "$tmp/decoded" >"$tmp/sim" 2>&1; then
		cat "$tmp/sim"
		echo "accel.sh: the self-test failed in the simulator" >&2
		exit 1
	fi
	cat "$tmp/decoded"
	why=$(verdict "$tmp/decoded") || { echo "accel.sh: $why" >&2; exit 1; }
	{
		echo "# DRY RUN on the simulator, not a board: test/hw/esp32c3/accel.sh --dry-run"
		grep -v '^#' "$tmp/decoded"
	} >>"$log"
	echo "accel.sh: pass (simulator); logged to $log"
	exit 0
fi

[ -n "$log" ] || log=$here/accel.board.log
if ! (cd "$tmp" && "$gyr" flash ${port:+--port "$port"} "$here/accel") >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "accel.sh: gyr flash failed (is the board plugged in, its USB-Serial-JTAG port the one named? does gyr build application images for the part yet, docs/esp.md §12?)" >&2
	exit 1
fi
cat "$tmp/out"
if [ -n "$serial" ]; then
	"$gyr" build "$prog" -o "$tmp/accel.hex" >/dev/null 2>&1 || { echo "accel.sh: the log table could not be built" >&2; exit 1; }
	"$gyr" flash --monitor "$tmp/accel.fmt" --port "$serial" --until 10s >"$tmp/decoded" 2>&1
	cat "$tmp/decoded"
	why=$(verdict "$tmp/decoded") || { echo "accel.sh: FAIL: $why" >&2; exit 1; }
	observed=$(grep "accel: " "$tmp/decoded" | head -n 2)
else
	cat <<'EOF2'

The board was reset into the self-test. After about a tenth of a second
its blue LED (GPIO8, beside the antenna) must be steadily on: every check
passed. A blinking LED (once a second) is a failure; a USB-serial adapter
on GPIO21 (-s PORT) then says which check failed.
EOF2
	if [ "$yes" -eq 0 ]; then
		printf 'Is the LED steadily on? [y/N] '
		read -r answer
		case $answer in y | Y | yes) ;; *) echo "accel.sh: not logged"; exit 1 ;; esac
	fi
	observed="observed: the LED on GPIO8 steadily on"
fi
{
	echo "# test/hw/esp32c3/accel.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$gyr" --version 2>/dev/null | head -n 1)"
	grep '^blob \|^esp: \|^  0x' "$tmp/out"
	echo "$observed"
} >>"$log"
echo "accel.sh: pass; logged to $log"
