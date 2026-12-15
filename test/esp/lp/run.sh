#!/bin/sh
# The concept's LP-core beacon on the ESP32-C6 in the simulator, visible in
# its VCD (Phase 3 task 59, docs/cores.md §11): beacon/ runs for 125 s with
# the mock SHT40 on LP_GPIO6/7 (beacon.run.sim's script), --vcd to a file,
# and the VCD must show
#
#   - the HP core off (sleep0 high for more than 5 s at a time) three
#     times, its two wakes at 50 s and 110 s, each within 0.2 s of the
#     sixth sample (the samples are 10 s apart from the LP core's start);
#   - an SHT40 transaction on the LP I2C's SCL (GPIO7) every 10 s, 13 of
#     them from 0 to 120 s, each 10 to 10.05 s after the one before (the
#     LP core's loop waits 10 s after its measurement, which takes the
#     SHT40's 8.3 ms and the polls around it);
#   - the LP core (sleep1) asleep at least 98 % of the time after its
#     start (its tick wakes it every millisecond, and it polls the SHT40
#     while it measures);
#
# and the log the twelve samples in order. It prints what it measured.
#
# usage: test/esp/lp/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/esp/lp
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-lp.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
sed 1d "$dir/beacon.run.sim" >"$tmp/run.sim"
if ! (cd "$tmp" && "$gyr" sim --std "$root/std" "$dir/beacon" "$tmp/run.sim" --vcd "$tmp/beacon.vcd") \
	>"$tmp/out" 2>&1 </dev/null; then
	cat "$tmp/out"
	echo "lp: the beacon's run failed"
	exit 1
fi
awk '
/^\$var/ { id[$5] = $4 }
/^\$enddefinitions/ { scl = id["GPIO7"]; s0 = id["sleep0"]; s1 = id["sleep1"]; defs = 1; next }
!defs { next }
/^#/ { t = substr($0, 2) * 1e-11; next }
{
	v = substr($0, 1, 1); w = substr($0, 2)
	if (w == s0) {
		if (v == "1") { off0 = t }
		else if (off0 >= 0 && t - off0 > 5) { wake[++nw] = t }
		if (v == "0") off0 = -1
		else off0 = t
	} else if (w == s1) {
		if (!started1 && v == "1") { started1 = 1; t1 = t }   # its first wfi: it runs
		if (started1) {
			if (v == "1") { up1 = t } else if (up1 > 0) { asleep1 += t - up1; up1 = 0 }
		}
	} else if (w == scl && v == "0") {
		if (!nb || t - last > 1) burst[++nb] = t
		last = t
	}
}
END {
	end = t
	if (up1 > 0) asleep1 += end - up1
	bad = 0
	if (nw != 2 || wake[1] < 50 || wake[1] > 50.2 || wake[2] < 110 || wake[2] > 110.2) {
		printf "lp: the HP core woke %d times from a long sleep (%.3f s, %.3f s), not at 50 and 110 s\n", nw, wake[1], wake[2]
		bad = 1
	} else
		printf "lp: the HP core off between its wakes, woken at %.6f s and %.6f s\n", wake[1], wake[2]
	ok = nb == 13 && burst[1] < 0.01
	for (k = 2; k <= nb; k++) {
		d = burst[k] - burst[k - 1]
		if (d < 10 || d > 10.05) ok = 0
	}
	if (!ok) {
		printf "lp: %d SHT40 transactions on GPIO7:", nb
		for (k = 1; k <= nb; k++) printf " %.3f", burst[k]
		printf "; not one every 10 s from 0 to 120 s\n"
		bad = 1
	} else
		printf "lp: 13 SHT40 transactions on LP_GPIO7, from %.6f s to %.6f s, %.6f s apart\n", burst[1], burst[13], (burst[13] - burst[1]) / 12
	f = (end - t1) > 0 ? 100 * asleep1 / (end - t1) : 0
	if (f < 98) { printf "lp: the LP core asleep %.3f %% of the time after its start, not 98 %%\n", f; bad = 1 }
	else printf "lp: the LP core asleep %.3f %% of the time after its start at %.6f s\n", f, t1
	exit bad
}' "$tmp/beacon.vcd" || fail=1
n=$(grep -c '^log .* info  sample [0-9]*: ' "$tmp/out")
order=$(grep '^log .* info  sample ' "$tmp/out" | awk '{ if ($5 + 0 != NR - 1) bad = 1 } END { print bad + 0 }')
if [ "$n" -ne 12 ] || [ "$order" -ne 0 ]; then
	echo "lp: $n samples in the log (order $order), not 0 to 11 in order"
	fail=1
else
	echo "lp: the log holds samples 0 to 11 in order"
fi
exit $fail
