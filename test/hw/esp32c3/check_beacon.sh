#!/bin/sh
# Checks a beacon log (Phase 3 task 61, docs/beacon.md §5): what `mote
# flash --monitor --frames` printed from a board running
# test/hw/esp32c3/beacon, or what `mote sim --frames --log` wrote for its
# simulator program. Each frame is common.frame's Sample, 13 bytes: seq
# (u16), the temperature (q<8,8>), the node's name ([u8; ..8]: its length,
# then 8 bytes), little-endian. The log passes when
#
# - its first line is the monitor's header ("# monitor …") or the
#   simulator's ("# simulator output, not a board log: …");
# - no frame was dropped (no "?" line) and every frame has 13 bytes and a
#   name of at most 8 printable bytes;
# - the sequence numbers go up by one from frame to frame (mod 65536):
#   none lost, none repeated; with -s (the deep-sleep variant, whose
#   number survives in rtc_sram) the same, across the resets;
# - every temperature is plausible: within -t LO:HI degrees C (default
#   -10:50, a room or a roof);
# - every gap between two frames is the period -p SECONDS (default 5)
#   within 10 %;
# - the frames cover at least -m SECONDS (default 600, ten minutes): from
#   the first to the last, plus one period;
# - with -s, the header has a line "# sleep current: N UNIT" (UNIT uA,
#   µA or mA): the current measured once by hand, a number. A simulator
#   log says "# sleep current: not measured (…)" and passes with a note;
#   a board log must give the number.
#
# usage: test/hw/esp32c3/check_beacon.sh [-m SECONDS] [-p SECONDS] [-t LO:HI] [-s] LOG
set -u
min=600
period=5
range=-10:50
sleep=0
while [ $# -gt 1 ]; do
	case $1 in
	-m) min=$2; shift ;;
	-p) period=$2; shift ;;
	-t) range=$2; shift ;;
	-s) sleep=1 ;;
	*) break ;;
	esac
	shift
done
if [ $# -ne 1 ] || [ ! -r "$1" ]; then
	echo "usage: $0 [-m SECONDS] [-p SECONDS] [-t LO:HI] [-s] LOG" >&2
	exit 2
fi
awk -v min="$min" -v period="$period" -v range="$range" -v sleep="$sleep" -v name="$1" '
function fail(msg) { print "FAIL  beacon: " name ":" NR ": " msg; bad++ }
function hex(s,    i, c, v) {
	v = 0
	for (i = 1; i <= length(s); i++) {
		c = index("0123456789abcdef", substr(tolower(s), i, 1)) - 1
		if (c < 0) return -1
		v = v * 16 + c
	}
	return v
}
BEGIN {
	split(range, r, ":")
	lo = r[1] + 0; hi = r[2] + 0
	bad = 0; n = 0; board = 0; current = ""
}
NR == 1 {
	if ($0 ~ /^# monitor /) board = 1
	else if ($0 !~ /^# simulator output, not a board log: /) fail("the first line is neither the monitor'"'"'s header nor the simulator'"'"'s")
}
/^# sleep current: / {
	current = substr($0, 18)
	next
}
/^#/ { next }
$2 == "?" { fail("a frame was dropped: " $0); next }
$2 != "frame" { fail("not a frame line: " $0); next }
{
	t = $1 + 0
	if ($3 != 13 || $4 != "bytes:" || NF != 17) { fail("a frame of " $3 " bytes, not a Sample'"'"'s 13"); next }
	for (i = 0; i < 13; i++) b[i] = hex($(5 + i))
	seq = b[0] + 256 * b[1]
	raw = b[2] + 256 * b[3]
	if (raw >= 32768) raw -= 65536
	temp = raw / 256
	len = b[4]
	node = ""
	if (len > 8) fail("the node'"'"'s name is " len " bytes long, more than 8")
	for (i = 0; i < len && i < 8; i++) {
		if (b[5 + i] < 32 || b[5 + i] > 126) { fail("the node'"'"'s name has a byte that is not printable"); break }
		node = node sprintf("%c", b[5 + i])
	}
	if (n == 0) { first = seq; t0 = t; tmin = temp; tmax = temp; node0 = node }
	else {
		if (seq != (last + 1) % 65536) fail("seq " seq " after " last ": " (seq == last ? "repeated" : "frames lost"))
		gap = t - tl
		if (gap < period * 0.9 || gap > period * 1.1) fail(sprintf("%.3f s since the last frame, not %s s within 10 %%", gap, period))
		if (n == 1 || gap < gmin) gmin = gap
		if (n == 1 || gap > gmax) gmax = gap
		if (node != node0) fail("the node is " node ", it was " node0)
	}
	if (temp < lo || temp > hi) fail(sprintf("%.3f C is not plausible (outside %s..%s C)", temp, lo, hi))
	if (temp < tmin) tmin = temp
	if (temp > tmax) tmax = temp
	last = seq; tl = t; n++
}
END {
	if (n == 0) { fail("no frames"); exit 1 }
	span = tl - t0 + period
	if (span < min) fail(sprintf("the frames cover %.1f s, less than %s s", span, min))
	if (sleep) {
		if (current == "") fail("no \"# sleep current:\" line in the header")
		else if (current ~ /^[0-9]+(\.[0-9]+)? ?(uA|µA|mA)/) note = "sleep current " current
		else if (!board && current ~ /^not measured/) note = "sleep current not measured (a simulator log)"
		else fail("the sleep current is not a number with uA, µA or mA: " current)
	}
	if (bad) exit 1
	printf "ok    beacon: %s: %d frames from %s, seq %d..%d in order, %.3f..%.3f C, %.3f..%.3f s apart, %.1f s covered%s\n",
		(board ? "board log" : "simulator log"), n, node0, first, last, tmin, tmax, (n > 1 ? gmin : 0),
		(n > 1 ? gmax : 0), span, (note != "" ? "; " note : "")
}' "$1"
