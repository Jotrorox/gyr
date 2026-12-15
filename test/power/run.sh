#!/bin/sh
# The wake counter's evidence without a board (Phase 3 task 59,
# docs/power.md §7): test/hw/esp32c3/wake.sh --dry-run runs it in the
# simulator for ten wakes and checks the log with test/hw/check_wake.sh;
# then check_wake.sh must refuse logs that are wrong in each way it checks
# (a count that starts again, a gap, a period out of tolerance, no cold
# boot, too few wakes).
#
# usage: test/power/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-power.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
if GYR=$gyr sh "$root/test/hw/esp32c3/wake.sh" --dry-run >"$tmp/dry" 2>&1; then
	cat "$tmp/dry"
else
	cat "$tmp/dry"
	echo "power: wake.sh --dry-run failed"
	fail=1
fi
# bad LOG CASE: check_wake.sh must refuse it
bad() {   # bad LOG CASE [check_wake.sh options], -n 3 -p 1 first
	log=$1
	what=$2
	shift 2
	if sh "$root/test/hw/check_wake.sh" -n 3 -p 1 "$@" "$log" >"$tmp/check" 2>&1; then
		echo "power: check_wake.sh passed a log with $what"
		fail=1
	else
		echo "power: check_wake.sh refuses $what: $(head -n 1 "$tmp/check")"
	fi
}
printf '# monitor\n0.000020 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 1\n3.000020 info  wake 2\n' >"$tmp/again.log"
bad "$tmp/again.log" "a count that starts again"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 3\n3.000020 info  wake 4\n' >"$tmp/gap.log"
bad "$tmp/gap.log" "a gap"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n2.100020 info  wake 2\n3.200020 info  wake 3\n' >"$tmp/slow.log"
bad "$tmp/slow.log" "a mean period out of tolerance (1.1 s for 1 s)"
# a period off by more than the bound, the mean right: 3 s, one record
# 1.2 s late (no host stays that late)
printf '0.5 info  cold boot\n3.5 info  wake 1\n7.7 info  wake 2\n9.5 info  wake 3\n12.5 info  wake 4\n' >"$tmp/late.log"
bad "$tmp/late.log" "a single period out of its bound" -p 3
# the board's jitter passes: records up to 0.6 s late, the mean 3 s
printf '0.9 info  cold boot\n4.1 info  wake 1\n6.7 info  wake 2\n10.3 info  wake 3\n13.1 info  wake 4\n' >"$tmp/jitter.log"
if sh "$root/test/hw/check_wake.sh" -n 4 -p 3 "$tmp/jitter.log" >"$tmp/check" 2>&1; then
	echo "power: check_wake.sh passes a host's jitter: $(cat "$tmp/check")"
else
	cat "$tmp/check"
	echo "power: check_wake.sh refused a log with only a host's jitter"
	fail=1
fi
# the board's run before the slow clock was calibrated: wakes 2.743 s apart
printf '1.2 info  cold boot\n4.0 info  wake 1\n6.743 info  wake 2\n9.486 info  wake 3\n12.229 info  wake 4\n' >"$tmp/uncal.log"
bad "$tmp/uncal.log" "an uncalibrated slow clock's periods (2.743 s for 3 s)" -p 3
printf '1.000020 info  wake 1\n2.000020 info  wake 2\n3.000020 info  wake 3\n' >"$tmp/nocold.log"
bad "$tmp/nocold.log" "no cold boot"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n' >"$tmp/few.log"
bad "$tmp/few.log" "too few wakes"
printf '0.000020 info  cold boot\n0.500000 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 2\n3.000020 info  wake 3\n' >"$tmp/twice.log"
bad "$tmp/twice.log" "a second cold boot"
exit $fail
