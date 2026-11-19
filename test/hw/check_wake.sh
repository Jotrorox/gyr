#!/bin/sh
# Checks a log of the wake counter (test/hw/esp32c3/wake, Phase 3 task 59,
# docs/power.md §7) in the format of `mote flash --monitor` (docs/flash.md
# §6), which `mote sim --log` writes too: '#' lines, then one record per
# line, "TIME LEVEL TEXT".
#
#   test/hw/check_wake.sh [-n WAKES] [-p PERIOD] [-t PCT] [-b SECONDS] LOG
#
#   -n WAKES    how many wakes the log must hold after its cold boot
#               (default 10)
#   -p PERIOD   the period of the wakes, in seconds (default 3:
#               power.wake_every(3.s()))
#   -t PCT      the tolerance of the mean period, in percent (default 3)
#   -b SECONDS  the bound of each single period, in seconds (default 1)
#
# What the log's times can say: they are the host's, from opening the port
# (docs/flash.md §11), and each record comes after the part has woken, and
# the host has enumerated the USB-Serial-JTAG port again and reopened it
# (docs/power.md §2.1), which on a board varies by a few hundred
# milliseconds from wake to wake (about ±0.6 s seen on a SuperMini). So
# the period is judged by its mean, from wake 1 to the last wake (each
# record the same way late, the wakes' own schedule is what remains),
# within PCT of PERIOD, and each single period, the cold boot's to wake 1
# too, only within PERIOD ± SECONDS.
#
# The log must hold a "cold boot" record, then "wake 1", "wake 2", ...
# "wake N" in order without a gap or a repeat (the count survived each
# deep sleep in rtc_sram, and started from 0 at the cold boot alone). It
# prints what it found and exits 0 when every check holds, 1 when one
# fails, 2 on bad usage.

wakes=10
period=3
tol=3
bound=1
usage="usage: check_wake.sh [-n WAKES] [-p PERIOD] [-t PCT] [-b SECONDS] LOG"
while getopts n:p:t:b: opt; do
	case $opt in
	n) wakes=$OPTARG ;;
	p) period=$OPTARG ;;
	t) tol=$OPTARG ;;
	b) bound=$OPTARG ;;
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
awk -v want="$wakes" -v period="$period" -v tol="$tol" -v bound="$bound" '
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
	if (d < period - bound || d > period + bound) {
		printf "check_wake: wake %d %.6f s after the record before it, not %s s within %s s\n", n, d, period, bound
		bad = 1
	}
	if (d < lo || !got) lo = d
	if (d > hi) hi = d
	if (n == 1) first = t
	got = n; last = t; next
}
END {
	if (!cold) { print "check_wake: no cold boot in the log"; bad = 1 }
	if (got < want) { printf "check_wake: %d wakes, not %d\n", got, want; bad = 1 }
	if (got >= 2) {
		mean = (last - first) / (got - 1)
		if (mean < period * (1 - tol / 100) || mean > period * (1 + tol / 100)) {
			printf "check_wake: the mean period from wake 1 to wake %d is %.6f s, not %s s within %s %%\n", got, mean, period, tol
			bad = 1
		}
	}
	if (!bad)
		printf "check_wake: a cold boot, then wakes 1 to %d in order, a mean period of %.6f s (%s s within %s %%), each %.6f to %.6f s (within %s s)\n", got, mean, period, tol, lo, hi, bound
	exit bad
}' "$log"
