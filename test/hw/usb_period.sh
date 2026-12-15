#!/bin/sh
# Times the probe (test/hw/attiny85/probe) on a Digispark through USB alone
# (docs/hw.md §6). While the probe runs it holds D- low, so the host sees
# no device; when it resets, micronucleus enumerates again as 16d0:0753
# for about 5 s and then starts the probe again. This script polls for
# that device, records each disappearance (the probe starts) and each
# reappearance (the probe reset, plus the bootloader's way back onto the
# bus), and checks every absence against the probe's run time.
#
#   test/hw/usb_period.sh [-T SECONDS] [-t PCT] [-c COUNT] [-i INTERVAL] [-w SECONDS] [-f FILE] [-r FILE]
#
#   -T SECONDS   the probe's run time, its RUN (default 60)
#   -t PCT       the RC oscillator's tolerance, in percent (default 2)
#   -c COUNT     how many absences to time (default 3)
#   -i INTERVAL  seconds between two polls (default 0.05)
#   -w SECONDS   give up after this long (default COUNT x (T + 15) + 30)
#   -f FILE      read "TIME present|absent" lines from FILE instead of
#                polling (a recorded or made-up run)
#   -r FILE      record what it sees in FILE, in the format -f reads: the
#                first poll and every change, "TIME present|absent", the
#                times as the clock printed them (a board's run, kept and
#                checked again later)
#
# An absence must last T, within the tolerance, plus the latency from the
# reset to the device on the bus again: at least 0.5 s (micronucleus
# holds D- low for 500.9 ms before it connects, and the host waits 100 ms
# before it enumerates a new device; less the poll interval at each end)
# and at most 3 s (the same, an enumeration, and the host's own delay),
# each widened by the clock's resolution. docs/hw.md §6 says why.
#
# The poll and the clock can be replaced, for tests and other hosts:
#   USB_POLL   a command that prints "present" or "absent"
#   USB_CLOCK  a command that prints the time in seconds
#   USB_SLEEP  the command that waits INTERVAL seconds (default: sleep)
# By default the device is looked for with `ioreg -p IOUSB -l` on macOS
# and in /sys/bus/usb/devices on Linux, and the clock is the first of
# `date +%s.%N` (GNU), perl's Time::HiRes and `date +%s` that works.
# Exits 0 when every absence holds, 1 when one does not or the time is
# up, 2 on bad usage.

T=60
tol=2
count=3
interval=0.05
wait=
file=
record=
usage="usage: usb_period.sh [-T SECONDS] [-t PCT] [-c COUNT] [-i INTERVAL] [-w SECONDS] [-f FILE] [-r FILE]"
while getopts T:t:c:i:w:f:r: opt; do
	case $opt in
	T) T=$OPTARG ;;
	t) tol=$OPTARG ;;
	c) count=$OPTARG ;;
	i) interval=$OPTARG ;;
	w) wait=$OPTARG ;;
	f) file=$OPTARG ;;
	r) record=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ $# -ne 0 ]; then
	echo "$usage" >&2
	exit 2
fi
if [ -n "$file" ] && [ ! -r "$file" ]; then
	echo "usb_period: cannot read '$file'" >&2
	exit 2
fi
# (true, not the special builtin :, whose redirection failing ends a POSIX
# bash, Git for Windows' sh, with 1)
if [ -n "$record" ] && ! true >"$record"; then
	echo "usb_period: cannot write '$record'" >&2
	exit 2
fi
[ -n "$wait" ] || wait=$(awk -v c="$count" -v T="$T" 'BEGIN { print c * (T + 15) + 30 }')

# The micronucleus bootloader: USB 16d0:0753 (5840:1875 in decimal).
poll_default() {
	if [ -d /sys/bus/usb/devices ]; then
		for d in /sys/bus/usb/devices/*; do
			if [ -r "$d/idVendor" ] && [ "$(cat "$d/idVendor")" = 16d0 ] &&
			   [ "$(cat "$d/idProduct" 2>/dev/null)" = 0753 ]; then
				echo present
				return
			fi
		done
		echo absent
	else
		ioreg -p IOUSB -l -w0 2>/dev/null | awk '
			/\+-o / { v = 0; p = 0 }
			/"idVendor" = 5840$/ { v = 1 }
			/"idProduct" = 1875$/ { p = 1 }
			v && p { found = 1 }
			END { print (found ? "present" : "absent") }'
	fi
}

clock_default() {
	t=$(date +%s.%N 2>/dev/null)
	case $t in
	*[!0-9.]* | *.) ;;
	*) echo "$t"; return ;;
	esac
	if t=$(perl -MTime::HiRes=time -e 'printf "%.3f\n", time' 2>/dev/null); then
		echo "$t"
		return
	fi
	date +%s
}

# The clock's resolution, from what it prints.
resolution() {
	echo "$1" | awk '{ n = index($1, ".") ? length($1) - index($1, ".") : 0; r = 1
		for (i = 0; i < n && i < 9; i++) r /= 10; print r }'
}

poll() { if [ -n "${USB_POLL:-}" ]; then sh -c "$USB_POLL"; else poll_default; fi; }
now() { if [ -n "${USB_CLOCK:-}" ]; then sh -c "$USB_CLOCK"; else clock_default; fi; }
pause() { ${USB_SLEEP:-sleep} "$interval" 2>/dev/null || sleep 1; }

events() {
	if [ -n "$file" ]; then
		cat "$file"
		return
	fi
	while :; do
		s=$(poll)
		t=$(now)
		echo "$t $s" || return 0
		pause
	done
}

first=$(if [ -n "$file" ]; then awk 'NF { print $1; exit }' "$file" 2>/dev/null; else now; fi)
res=$(resolution "$first")
echo "usb_period: polling for micronucleus (16d0:0753) every $interval s, clock resolution $res s; the probe runs $T s"

events | awk -v T="$T" -v tol="$tol" -v count="$count" -v wait="$wait" -v res="$res" -v interval="$interval" \
	-v record="$record" '
BEGIN {
	lo = T * (1 - tol / 100) + 0.5 - interval - res
	hi = T * (1 + tol / 100) + 3 + interval + res
	printf "window    each absence within %.3f .. %.3f s\n", lo, hi
}
NF < 1 { next }
{
	t = $1 + 0
	if (start == "") start = t
	if (t - start > wait) { timeout = 1; exit }
}
$2 != "present" && $2 != "absent" { next }
record != "" && $2 != prev { print $1, $2 > record; fflush(record) }
{
	if (prev == "") { prev = $2; since = t; printf "%10.3f %s at the start\n", t - start, $2; next }
	if ($2 == prev) next
	if ($2 == "absent") {
		printf "%10.3f gone: the probe starts", t - start
		if (seen) printf " (the bootloader was there %.3f s)", t - since
		printf "\n"
		gone = t; seen = 1
	} else if (gone != "") {
		d = t - gone
		n++
		ok = d >= lo && d <= hi
		bad += !ok
		printf "%10.3f back: absence %d lasted %.3f s, %s\n", t - start, n, d, ok ? "within the window" : "OUTSIDE the window"
		sum += d
	} else {
		printf "%10.3f back (no start seen before it)\n", t - start
		seen = 1
	}
	prev = $2; since = t
	if (n == count) exit
}
END {
	if (n) printf "measured  %d absence%s, mean %.3f s; the probe ran %.3f s plus the way back onto the bus\n", n, (n == 1 ? "" : "s"), sum / n, T
	if (timeout || n < count) {
		printf "FAIL  %d of %d absences seen%s\n", n, count, timeout ? " before the time ran out" : " before the input ended"
		exit 1
	}
	if (bad) {
		printf "FAIL  %d absence%s outside the window\n", bad, (bad == 1 ? "" : "s")
		exit 1
	}
	print "ok        every absence is the probe'\''s run time within the tolerance"
}'
