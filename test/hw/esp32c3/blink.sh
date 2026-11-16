#!/bin/sh
# Blink on an ESP32-C3 SuperMini, flashed through its ROM loader over the
# USB-Serial-JTAG port (Phase 3 tasks 57 and 58's hardware step;
# docs/esp.md §11): mote flash test/hw/esp32c3/blink writes Espressif's
# second-stage bootloader (a declared blob, vendor/esp32c3/), the
# partition table and the blink image (blink/blink.S, assembled by hand
# until Mote has a backend for the part), verifies them by MD5 and resets
# the board; then says what the board must show and asks whether it does.
# A yes is appended to test/hw/esp32c3/blink.board.log with the plan: a
# person's observation, which is all a blink can give.
#
# Plug the board in by USB; no button is needed (holding BOOT while
# plugging in enters download mode by hand if the reset sequence does
# not). Not part of the suite, except with --dry-run: then the port is the
# fake ROM loader's (FAKE_ESP names test_esp), yes is answered, and what
# is logged says DRY RUN and never goes to blink.board.log.
#
# usage: test/hw/esp32c3/blink.sh [-p PORT] [-y] [-l LOG] [--dry-run]
#        (MOTE: the mote binary, default ./mote; the port: -p, MOTE_PORT, or
#        the only USB CDC port)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
log=
port=
yes=0
dry=0
while [ $# -gt 0 ]; do
	case $1 in
	-p) port=$2; shift ;;
	-l) log=$2; shift ;;
	-y) yes=1 ;;
	--dry-run) dry=1; yes=1 ;;
	*) echo "usage: $0 [-p PORT] [-y] [-l LOG] [--dry-run]" >&2; exit 2 ;;
	esac
	shift
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-blink.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
if [ "$dry" -eq 1 ]; then
	fake=${FAKE_ESP:-$root/build-sh/test_esp}
	[ -x "$fake" ] || { echo "blink.sh: --dry-run needs the fake ROM loader: FAKE_ESP=.../test_esp" >&2; exit 2; }
	[ -n "$log" ] || log=/dev/null
	: >"$tmp/lines"
	"$fake" --serve c3 --lines "$tmp/lines" >"$tmp/fake.out" 2>&1 &
	fpid=$!
	n=0
	while [ ! -s "$tmp/fake.out" ] && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 1p "$tmp/fake.out")
	MOTE_ESP_LINES=$tmp/lines
	export MOTE_ESP_LINES
fi
[ -n "$log" ] || log=$here/blink.board.log
if ! "$mote" flash ${port:+--port "$port"} "$here/blink" >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "blink.sh: mote flash failed (is the board plugged in, its USB-Serial-JTAG port the one named?)" >&2
	exit 1
fi
cat "$tmp/out"
cat <<'EOF2'

The board was reset into blink. Its blue LED (GPIO8, beside the antenna)
must now blink evenly, a few times a second or slower (the image counts
a loop and sets no clock: the period depends on the clock the bootloader
leaves, and is no measurement). It must keep blinking for a minute: a
watchdog the image failed to stop would reset the board every few seconds.
EOF2
if [ "$yes" -eq 0 ]; then
	printf 'Does the LED blink like that? [y/N] '
	read -r answer
	case $answer in y | Y | yes) ;; *) echo "blink.sh: not logged"; exit 1 ;; esac
fi
{
	if [ "$dry" -eq 1 ]; then
		echo "# DRY RUN against the fake ROM loader, not a board: test/hw/esp32c3/blink.sh --dry-run"
	else
		echo "# test/hw/esp32c3/blink.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$mote" --version 2>/dev/null | head -n 1)"
	fi
	grep '^blob \|^esp: \|^  0x' "$tmp/out"
	[ "$dry" -eq 1 ] || echo "observed: the LED on GPIO8 blinks"
} >>"$log"
echo "blink.sh: logged to $log"
