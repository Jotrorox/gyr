#!/bin/sh
# The self-tests without a board (docs/hw.md §15): what the suite can
# check of test/hw/selftest.sh's loop before a board runs it.
#
#   - each test's NAME.run.sim states the reboot time tests.txt gives it
#     (the RP2350's runs are golden cases of test/run.sh);
#   - each runs on the RP2040 too where tests.txt says so: the reboot into
#     BOOTSEL inside the same window (the RP2040's boot ROM's
#     reset_usb_boot), and fail's blinks without one;
#   - test/hw/selftest.sh --dry-run -f on both parts: every test flashed by
#     copy to a fake drive and run on the simulator behind it, each back in
#     its time (scaled; -t 2: 0.4 s, room for a loaded machine), fail
#     never, the log's lines; a tolerance no time
#     meets (FAIL: took), the failing test without -f,
#     an unknown test, no drive.
#
# usage: test/hw/selftest/run.sh MOTE ROOT

set -u
mote=$1
root=$(cd "$2" && pwd) || exit 2
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
dir=$root/test/hw/selftest
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-selftest-run.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "selftest/run.sh: $*"
	fail=1
}

# 1. The scripts against the table, and the RP2040's runs.
grep -v '^#' "$dir/tests.txt" | while read -r name at parts; do
	[ -n "$name" ] || continue
	sim=$dir/$name/$name.run.sim
	[ -f "$sim" ] || { no "$name has no $name.run.sim"; continue; }
	if [ "$at" != - ]; then
		ms=$((at * 1000))
		grep -q "^expect bootsel after ${ms}ms before $((ms + 5))ms$" "$sim" ||
			no "$name.run.sim does not expect the reboot at $at s (tests.txt)"
	else
		grep -q "^expect bootsel" "$sim" && no "$name.run.sim expects a reboot; tests.txt says it never does"
	fi
	case " $parts " in *" rp2040 "*) ;; *) continue ;; esac
	if ! (cd "$dir/$name" && "$mote" sim src/main.mt "$name.run.sim" --target rp2040) >"$tmp/out" 2>&1; then
		no "$name on the RP2040:"
		cat "$tmp/out"
	fi
	grep -q "^expect    [0-9]* met$" "$tmp/out" || no "$name on the RP2040 met no expectation"
done >"$tmp/sims"
[ ! -s "$tmp/sims" ] || { cat "$tmp/sims"; fail=1; }

# 2. The host's loop on a fake drive and board, both parts.
st=$root/test/hw/selftest.sh
for part in rp2350 rp2040; do
	log=$tmp/$part.log
	if ! MOTE=$mote sh "$st" --dry-run -f -t 2 -P "$part" -l "$log" >"$tmp/out" 2>&1; then
		no "selftest.sh --dry-run -f -P $part failed:"
		cat "$tmp/out"
		continue
	fi
	grep -v '^#' "$dir/tests.txt" | while read -r name at parts; do
		[ -n "$name" ] || continue
		case $name/" $parts " in
		baseline/*) grep -q "^baseline  back after [0-9.]* s" "$tmp/out" || echo "no baseline line" ;;
		fail/*" $part "*) grep -q "^fail      pass: no reboot within " "$tmp/out" || echo "fail came back" ;;
		*" $part "*) grep -q "^$(printf '%-9s' "$name") pass: " "$tmp/out" || echo "$name did not pass" ;;
		*) grep -q "^$(printf '%-9s' "$name") skipped: not for the $part" "$tmp/out" || echo "$name not skipped" ;;
		esac
	done >"$tmp/miss"
	[ ! -s "$tmp/miss" ] || { no "selftest.sh --dry-run -P $part: $(tr '\n' ';' <"$tmp/miss")"; cat "$tmp/out"; }
	n=$(grep -c "^[a-z]* *pass" "$tmp/out")
	grep -q "^selftest: $n passed, 0 failed, stopped at a test that did not come back$" "$tmp/out" ||
		{ no "selftest.sh --dry-run -P $part: no summary of $n passes"; cat "$tmp/out"; }
	head -n 1 "$log" | grep -q "^# test/hw/selftest.sh -P $part, .*, --dry-run -x 5$" &&
		[ "$(grep -c . "$log")" -eq "$(grep -c "^[a-z]" "$tmp/out")" ] ||
		{ no "the -P $part log is not the run's lines:"; cat "$log"; }
done

# 3. A tolerance no time meets: a FAIL line, the run goes on, exit 1.
if MOTE=$mote sh "$st" --dry-run -t 0.0001 pio lang >"$tmp/out" 2>&1; then
	no "a tolerance of 0.1 ms passed"
fi
[ "$(grep -c "^[a-z]* *FAIL: took [0-9.]* s, expected 0.4 ± 2e-05 s$" "$tmp/out")" -eq 2 ] &&
	grep -q "^selftest: 0 passed, 2 failed$" "$tmp/out" || { no "no FAIL: took for pio and lang:"; cat "$tmp/out"; }

# 4. The refusals.
MOTE=$mote sh "$st" --dry-run fail >"$tmp/out" 2>&1 && no "fail without -f ran"
grep -q "fail never comes back; give -f to run it (last)" "$tmp/out" || { no "no -f refusal:"; cat "$tmp/out"; }
MOTE=$mote sh "$st" --dry-run nosuch >"$tmp/out" 2>&1 && no "an unknown test ran"
grep -q "no test nosuch in" "$tmp/out" || { no "no unknown-test refusal:"; cat "$tmp/out"; }
MOTE=$mote MOTE_SELFTEST_WAIT=1 sh "$st" -d "$tmp/nodrive" -l "$tmp/none.log" >"$tmp/out" 2>&1 && no "no drive passed"
grep -q "no RP2350 drive (looked at $tmp/nodrive for 1 s): hold BOOTSEL" "$tmp/out" ||
	{ no "no 'no RP2350 drive':"; cat "$tmp/out"; }
[ ! -f "$tmp/none.log" ] || no "a run without a drive wrote its log"

[ "$fail" -eq 0 ] && echo "selftest/run.sh: ok"
exit "$fail"
