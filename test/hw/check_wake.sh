#!/bin/sh
# Checks a log of the wake counter (test/hw/esp32c3/wake, Phase 3 task 59,
# docs/power.md §7) in the format of `mote flash --monitor` (docs/flash.md
# §6), which `mote sim --log` writes too: '#' lines, then one record per
# line, "TIME LEVEL TEXT".
#
#   test/hw/check_wake.sh [-n WAKES] [-p PERIOD] [-t PCT] LOG
#
#   -n WAKES   how many wakes the log must hold after its cold boot
#              (default 10)
#   -p PERIOD  the expected time from one record to the next, in seconds
#              (default 3: power.wake_every(3.s()))
#   -t PCT     the tolerance of each period, in percent (default 10: the
#              RTC's slow clock is RC_SLOW, uncalibrated, and a board's
#              boot through its ROM and second stage adds its own time)
#
# The log must hold a "cold boot" record, then "wake 1", "wake 2", ...
# "wake N" in order without a gap or a repeat (the count survived each
# deep sleep in rtc_sram, and started from 0 at the cold boot alone), each
# within PCT of PERIOD after the record before it. It prints what it
# found and exits 0 when every check holds, 1 when one fails, 2 on bad
# usage.

wakes=10
period=3
tol=10
usage="usage: check_wake.sh [-n WAKES] [-p PERIOD] [-t PCT] LOG"
while getopts n:p:t: opt; do
	case $opt in
	n) wakes=$OPTARG ;;
	p) period=$OPTARG ;;
	t) tol=$OPTARG ;;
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
	echo "check_wake: cannot read '$log'" >&2
	exit 2
fi
awk -v want="$wakes" -v period="$period" -v tol="$tol" '
/^#/ || NF < 3 { next }
{
	t = $1 + 0
	text = $3
	for (i = 4; i <= NF; i++)
		text = text " " $i
}
text == "cold boot" {
	if (cold) { printf "check_wake: a second cold boot at %s: the part was reset some other way\n", $1; bad = 1 }
	cold = 1; last = t; next
}
text ~ /^wake [0-9]+$/ {
	n = $4 + 0
	if (!cold) { printf "check_wake: wake %d before the cold boot\n", n; bad = 1 }
	if (n != got + 1) { printf "check_wake: wake %d after wake %d: the count did not survive the sleep\n", n, got; bad = 1 }
	d = t - last
	if (d < period * (1 - tol / 100) || d > period * (1 + tol / 100)) {
		printf "check_wake: wake %d %.6f s after the boot before it, not %s s within %s %%\n", n, d, period, tol
		bad = 1
	}
	if (d < lo || !got) lo = d
	if (d > hi) hi = d
	got = n; last = t; next
}
END {
	if (!cold) { print "check_wake: no cold boot in the log"; bad = 1 }
	if (got < want) { printf "check_wake: %d wakes, not %d\n", got, want; bad = 1 }
	if (!bad)
		printf "check_wake: a cold boot, then wakes 1 to %d in order, every %.6f to %.6f s (%s s within %s %%)\n", got, lo, hi, period, tol
	exit bad
}' "$log"
