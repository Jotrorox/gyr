#!/bin/sh
# The wake counter's evidence without a board (Phase 3 task 59,
# docs/power.md §7): test/hw/esp32c3/wake.sh --dry-run runs it in the
# simulator for ten wakes and checks the log with test/hw/check_wake.sh;
# then check_wake.sh must refuse logs that are wrong in each way it checks
# (a count that starts again, a gap, a period out of tolerance, no cold
# boot, too few wakes).
#
# usage: test/power/run.sh MOTE ROOT

set -u
mote=$1
root=$(cd "$2" && pwd)
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-power.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
if MOTE=$mote sh "$root/test/hw/esp32c3/wake.sh" --dry-run >"$tmp/dry" 2>&1; then
	cat "$tmp/dry"
else
	cat "$tmp/dry"
	echo "power: wake.sh --dry-run failed"
	fail=1
fi
# bad LOG CASE: check_wake.sh must refuse it
bad() {
	if sh "$root/test/hw/check_wake.sh" -n 3 -p 1 "$1" >"$tmp/check" 2>&1; then
		echo "power: check_wake.sh passed a log with $2"
		fail=1
	else
		echo "power: check_wake.sh refuses $2: $(head -n 1 "$tmp/check")"
	fi
}
printf '# monitor\n0.000020 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 1\n3.000020 info  wake 2\n' >"$tmp/again.log"
bad "$tmp/again.log" "a count that starts again"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 3\n3.000020 info  wake 4\n' >"$tmp/gap.log"
bad "$tmp/gap.log" "a gap"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n2.500020 info  wake 2\n3.500020 info  wake 3\n' >"$tmp/slow.log"
bad "$tmp/slow.log" "a period out of tolerance"
printf '1.000020 info  wake 1\n2.000020 info  wake 2\n3.000020 info  wake 3\n' >"$tmp/nocold.log"
bad "$tmp/nocold.log" "no cold boot"
printf '0.000020 info  cold boot\n1.000020 info  wake 1\n' >"$tmp/few.log"
bad "$tmp/few.log" "too few wakes"
printf '0.000020 info  cold boot\n0.500000 info  cold boot\n1.000020 info  wake 1\n2.000020 info  wake 2\n3.000020 info  wake 3\n' >"$tmp/twice.log"
bad "$tmp/twice.log" "a second cold boot"
exit $fail
