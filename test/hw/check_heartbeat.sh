#!/bin/sh
# Checks a log of the heartbeat program (test/hw/PART/heartbeat) in the
# format of `mote flash --monitor` (docs/flash.md §6): '#' lines, then one
# record per line, "TIME LEVEL TEXT". docs/hw.md §6 is the spec; it says
# where the expected values come from.
#
#   test/hw/check_heartbeat.sh [-P PART] [-p PERIOD] [-t PCT] [-n PRESSES] [-m SECONDS] LOG
#
#   -P PART     the part the program ran on, for the expected period:
#               attiny85 (the default; the Digispark at 16.5 MHz:
#               timer.after(500.ms()) counts 504 ticks of 16384 cycles,
#               0.500457 s) or atmega328p (the Uno at 16 MHz: 489 ticks,
#               0.500736 s)
#   -p PERIOD   the expected time between two heartbeat toggles, in seconds
#               (instead of the part's)
#   -t PCT      the tolerance for the internal RC oscillator, in percent
#               (default 2: docs/hw.md §6)
#   -n PRESSES  how many button toggles the log must hold (default 10)
#   -m SECONDS  how long the log must be, first heartbeat to last
#               (default 600: ten minutes)
#
# It measures the heartbeat's period from the first and the last heartbeat
# record and the toggle numbers they carry (so a lost record does not
# bend it), and counts the button's toggles, whose numbers must run 1, 2,
# ... without a gap. It prints what it measured and exits 0 when every
# check holds, 1 when one fails, 2 on bad usage.

period=
part=attiny85
tol=2
presses=10
min=600
usage="usage: check_heartbeat.sh [-P PART] [-p PERIOD] [-t PCT] [-n PRESSES] [-m SECONDS] LOG"
while getopts P:p:t:n:m: opt; do
	case $opt in
	P) part=$OPTARG ;;
	p) period=$OPTARG ;;
	t) tol=$OPTARG ;;
	n) presses=$OPTARG ;;
	m) min=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ -z "$period" ]; then
	case $part in
	attiny85) period=0.500457 ;;
	atmega328p) period=0.500736 ;;
	*) echo "check_heartbeat: no part '$part' (attiny85 or atmega328p; or give -p PERIOD)" >&2; exit 2 ;;
	esac
fi
if [ $# -ne 1 ]; then
	echo "$usage" >&2
	exit 2
fi
log=$1
if [ ! -r "$log" ]; then
	echo "check_heartbeat: cannot read '$log'" >&2
	exit 2
fi

awk -v period="$period" -v tol="$tol" -v presses="$presses" -v min="$min" -v name="$log" '
function fail(msg) { print "FAIL  " msg; bad = 1 }
/^#/ { next }
NF < 3 { next }
{
	t = $1 + 0
	text = $0
	sub(/^[^ ]+ +[^ ]+ +/, "", text)
}
$2 == "?" { skipped++; next }
text ~ /^led P[A-Z][0-7] toggle [0-9]+$/ {
	n = $NF + 0
	if (restart) next
	if (beats && n != last_n + 1) {
		if (n <= last_n) {
			restart = t
			next
		} else {
			lost += n - last_n - 1
		}
	}
	if (!beats) { t0 = t; n0 = n }
	t1 = t; n1 = n
	if (beats) {
		d = t - last_t
		if (n == last_n + 1 && (dmin == "" || d < dmin)) dmin = d
		if (n == last_n + 1 && (dmax == "" || d > dmax)) dmax = d
	}
	last_t = t; last_n = n; beats++
	next
}
text ~ /^button P[A-Z][0-7] toggle [0-9]+$/ {
	m = $NF + 0
	toggles++
	if (m != toggles && !wrong) wrong = sprintf("toggle %d is numbered %d", toggles, m)
	next
}
END {
	printf "log       %s\n", name
	if (beats < 2) {
		fail(sprintf("%d heartbeat records: the period cannot be measured", beats))
		exit 1
	}
	span = t1 - t0
	printf "length    %.3f s of heartbeat, %d records (toggles %d to %d)\n", span, beats, n0, n1
	if (span < min)
		fail(sprintf("the log holds %.3f s of heartbeat, less than %d s", span, min))
	if (restart)
		fail(sprintf("the heartbeat count starts again at %.6f s: the program restarted", restart))
	if (lost)
		printf "lost      %d heartbeat record%s (the toggle numbers skip them)\n", lost, (lost == 1 ? "" : "s")
	if (skipped)
		printf "skipped   %d stretch%s of bytes that started no record\n", skipped, (skipped == 1 ? "" : "es")
	p = span / (n1 - n0)
	dev = (p - period) / period * 100
	printf "period    %.6f s measured, %.6f s expected: %+.3f %% (tolerance %s %%)\n", p, period, dev, tol
	if (dmin != "")
		printf "intervals %.6f .. %.6f s between consecutive toggles\n", dmin, dmax
	if (dev > tol + 0 || -dev > tol + 0)
		fail(sprintf("the period is %+.3f %% off, more than %s %%", dev, tol))
	printf "button    %d toggles, %d expected\n", toggles, presses
	if (toggles != presses)
		fail(sprintf("%d button toggles, not %d", toggles, presses))
	if (wrong)
		fail("the button toggles do not count up from 1: " wrong)
	if (bad)
		exit 1
	print "ok        the heartbeat period is within the tolerance and every press toggled once"
}
' "$log"
