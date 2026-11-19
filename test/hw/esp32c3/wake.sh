#!/bin/sh
# The wake counter on an ESP32-C3 SuperMini (Phase 3 task 59, docs/power.md
# §7): flashes test/hw/esp32c3/wake through the ROM loader (mote flash, as
# blink.sh does), reads its USB-Serial-JTAG console with `mote flash
# --monitor` for long enough to see the cold boot and ten wakes, checks the
# log with test/hw/check_wake.sh, and appends the log, with how it was made,
# to test/hw/esp32c3/wake.board.log.
#
# The program wakes every 3 s (power.wake_every) and each boot waits for
# the host to enumerate the port again before it logs (hal.usbjtag's
# wait_host), so the console goes away and comes back every 3 s; the
# monitor waits for it each time (docs/flash.md §11.3). A cold boot and N
# wakes take 3 * N + 3 s.
#
# Not part of the suite, except with --dry-run: then no board is touched,
# the program runs in the simulator (`mote sim --log`) for as long, and the
# simulator's log is what is checked; nothing goes to wake.board.log (-l
# names a log for it).
#
# usage: test/hw/esp32c3/wake.sh [-p PORT] [-l LOG] [-n WAKES] [--dry-run]
#        (MOTE: the mote binary, default ./mote; the port: -p, MOTE_PORT, or
#        the only USB CDC port)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
port=
log=
dry=0
wakes=10
while [ $# -gt 0 ]; do
	case $1 in
	-p) port=$2; shift ;;
	-l) log=$2; shift ;;
	-n) wakes=$2; shift ;;
	--dry-run) dry=1 ;;
	*) echo "usage: $0 [-p PORT] [-l LOG] [-n WAKES] [--dry-run]" >&2; exit 2 ;;
	esac
	shift
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-wake.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
secs=$((3 * wakes + 3))
if [ "$dry" -eq 1 ]; then
	# the simulator's run, its log in the monitor's format
	if ! (cd "$tmp" && "$mote" sim "$here/wake" --until "${secs}s" --log "$tmp/wake.log") >"$tmp/out" 2>&1; then
		cat "$tmp/out"
		echo "wake.sh: mote sim failed" >&2
		exit 1
	fi
	[ -n "$log" ] || log=/dev/null
else
	[ -n "$log" ] || log=$here/wake.board.log
	if ! (cd "$tmp" && "$mote" flash ${port:+--port "$port"} "$here/wake") >"$tmp/out" 2>&1; then
		cat "$tmp/out"
		echo "wake.sh: mote flash failed (is the board plugged in, its USB-Serial-JTAG port the one named?)" >&2
		exit 1
	fi
	cat "$tmp/out"
	echo "wake.sh: the board sleeps and wakes every 3 s; reading its console for ${secs} s"
	if ! (cd "$tmp" && "$mote" flash --monitor wake.fmt ${port:+--port "$port"} --until "${secs}s") \
		>"$tmp/wake.log" 2>"$tmp/mon.err"; then
		cat "$tmp/mon.err"
		echo "wake.sh: mote flash --monitor failed" >&2
		exit 1
	fi
fi
if ! sh "$root/test/hw/check_wake.sh" -n "$wakes" -p 3 "$tmp/wake.log" >"$tmp/check"; then
	cat "$tmp/wake.log" "$tmp/check"
	exit 1
fi
cat "$tmp/check"
{
	if [ "$dry" -eq 1 ]; then
		echo "# DRY RUN in the simulator, not a board: test/hw/esp32c3/wake.sh --dry-run"
	else
		echo "# test/hw/esp32c3/wake.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$mote" --version 2>/dev/null | head -n 1)"
	fi
	cat "$tmp/wake.log" "$tmp/check"
} >>"$log"
[ "$log" = /dev/null ] || echo "wake.sh: logged to $log"
