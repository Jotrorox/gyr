#!/bin/sh
# Checks a log of log_temp (std/drivers/sht40/examples/log_temp.mt, the
# third hardware program) in the format of `mote flash --monitor`
# (docs/flash.md §6): '#' lines, then one record per line, "TIME LEVEL
# TEXT". docs/drivers.md §5 is the spec; it says where the expected values
# come from.
#
#   test/hw/check_temp.sh [-p PERIOD] [-t PCT] [-n READINGS] [-l LOW] [-h HIGH] LOG
#
#   -p PERIOD   the expected time between two readings, in seconds
#               (default 2.010: timer.delay(2.s()) and the reading, about
#               10 ms: the sensor measures up to 8.3 ms)
#   -t PCT      the tolerance for the internal RC oscillator, in percent
#               (default 2: docs/hw.md §6)
#   -n READINGS how many readings the log must hold (default 10)
#   -l LOW      the lowest plausible temperature, degrees C (default 5)
#   -h HIGH     the highest plausible temperature, degrees C (default 45):
#               a room the board sits in
#
# Plausible means: every reading is a temperature, not an error record
# ("does not answer", "CRC error"); every temperature lies within LOW ..
# HIGH; the readings count up by one (a lost record is reported, a count
# that goes back is a restart and fails); and the time between them,
# measured from the first and the last reading and their numbers, is
# PERIOD within PCT. It prints what it measured and exits 0 when every
# check holds, 1 when one fails, 2 on bad usage.

period=2.010
tol=2
need=10
low=5
high=45
usage="usage: check_temp.sh [-p PERIOD] [-t PCT] [-n READINGS] [-l LOW] [-h HIGH] LOG"
while getopts p:t:n:l:h: opt; do
	case $opt in
	p) period=$OPTARG ;;
	t) tol=$OPTARG ;;
	n) need=$OPTARG ;;
	l) low=$OPTARG ;;
	h) high=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ $# -ne 1 ]; then
	echo "$usage" >&2
	exit 2
fi
log=$1
if [ ! -r "$log" ]; then
	echo "check_temp: cannot read '$log'" >&2
	exit 2
fi

awk -v period="$period" -v tol="$tol" -v need="$need" -v low="$low" -v high="$high" \
	-v name="$log" '
function fail(msg) { print "FAIL  " msg; bad = 1 }
/^#/ { next }
NF < 3 { next }
{
	t = $1 + 0
	text = $0
	sub(/^[^ ]+ +[^ ]+ +/, "", text)
}
$2 == "?" { skipped++; next }
text ~ /^reading [0-9]+: / {
	split(text, w, /[ :]+/)
	n = w[2] + 0
	if (restart) next
	if (text !~ / C$/) {
		errors++
		if (!first_error) first_error = text
		next
	}
	c = w[3] + 0
	if (readings && n != last_n + 1) {
		if (n <= last_n) {
			restart = t
			next
		}
		lost += n - last_n - 1
	}
	if (!readings) { t0 = t; n0 = n; cmin = c; cmax = c }
	if (c < cmin) cmin = c
	if (c > cmax) cmax = c
	if ((c < low + 0 || c > high + 0) && !outside) outside = sprintf("reading %d is %s C", n, w[3])
	t1 = t; n1 = n
	last_n = n; readings++
	next
}
END {
	printf "log       %s\n", name
	printf "readings  %d temperatures (readings %d to %d), %d expected\n", readings, n0, n1, need
	if (readings < need + 0)
		fail(sprintf("%d readings, fewer than %d", readings, need))
	if (errors)
		fail(sprintf("%d reading%s failed (the first: %s)", errors, (errors == 1 ? "" : "s"), first_error))
	if (restart)
		fail(sprintf("the reading count starts again at %.6f s: the program restarted", restart))
	if (lost)
		printf "lost      %d record%s (the reading numbers skip them)\n", lost, (lost == 1 ? "" : "s")
	if (skipped)
		printf "skipped   %d stretch%s of bytes that started no record\n", skipped, (skipped == 1 ? "" : "es")
	if (readings) {
		printf "range     %.3f .. %.3f C, plausible %s .. %s C\n", cmin, cmax, low, high
		if (outside)
			fail(sprintf("a temperature outside %s .. %s C: %s", low, high, outside))
	}
	if (readings >= 2) {
		p = (t1 - t0) / (n1 - n0)
		dev = (p - period) / period * 100
		printf "period    %.6f s measured, %.6f s expected: %+.3f %% (tolerance %s %%)\n", p, period, dev, tol
		if (dev > tol + 0 || -dev > tol + 0)
			fail(sprintf("the period is %+.3f %% off, more than %s %%", dev, tol))
	}
	if (bad)
		exit 1
	print "ok        every reading is a plausible temperature, at the expected period"
}
' "$log"
