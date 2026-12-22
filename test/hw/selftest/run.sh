#!/bin/sh
# The self-tests without a board (docs/hw.md §15): what the suite can
# check of test/hw/selftest.sh's loop before a board runs it.
#
#   - each test's NAME.run.sim states the reboot time tests.txt gives it,
#     a pass's, or 8 + N s for an hN and 20 + N s for an fN (the RP2350's
#     runs are golden cases of test/run.sh);
#   - each runs on the RP2040 too where tests.txt says so: the reboot into
#     BOOTSEL inside the same window (the RP2040's boot ROM's
#     reset_usb_boot), fail's after its blinks;
#   - test/hw/selftest.sh --dry-run on both parts: every test flashed by
#     copy to a fake drive and run on the simulator behind it, each back in
#     its time (scaled; -t 2: 0.4 s, room for a loaded machine), the log's
#     lines; then with -f and -x 2 (half a second between two codes, a
#     quarter scaled) the tests that stop on purpose, each read as
#     tests.txt says; a table that expects hang and fail to pass: each
#     read as what it did (back after: stopped after check 2, check 3
#     failed); a test that does not come back, and the one after it named
#     as not run; incorrect expected times (FAIL: took), a test that
#     stops on purpose without -f, an unknown test, no drive.
#
# usage: test/hw/selftest/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd) || exit 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/hw/selftest
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-selftest-run.XXXXXX") || exit 2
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
	case $at in
	h*) ms=$(((8 + ${at#h}) * 1000)) ;;
	f*) ms=$(((20 + ${at#f}) * 1000)) ;;
	*) ms=$((at * 1000)) ;;
	esac
	# the window: from the table's time, at most 140 ms wide (the RP2350's
	# start is 64 ms after reset, the crystal's start-up; guard starts twice)
	w=$(sed -n "s/^expect bootsel after ${ms}ms before \([0-9]*\)ms$/\1/p" "$sim")
	[ -n "$w" ] && [ "$w" -gt "$ms" ] && [ "$w" -le $((ms + 140)) ] ||
		no "$name.run.sim does not expect the reboot at $ms ms ($at, tests.txt)"
	case " $parts " in *" rp2040 "*) ;; *) continue ;; esac
	if ! (cd "$dir/$name" && "$gyr" sim src/main.gyr "$name.run.sim" --target rp2040) >"$tmp/out" 2>&1; then
		no "$name on the RP2040:"
		cat "$tmp/out"
	fi
	grep -q "^expect    [0-9]* met$" "$tmp/out" || no "$name on the RP2040 met no expectation"
done >"$tmp/sims"
[ ! -s "$tmp/sims" ] || { cat "$tmp/sims"; fail=1; }

# 2. The host's loop on a fake drive and board, both parts: the tests
# that pass, then (-f, -x 2) those that stop on purpose.
st=$root/test/hw/selftest.sh
purpose=$(grep -v '^#' "$dir/tests.txt" | awk '$2 ~ /^[hf]/ { printf "%s ", $1 }')
for part in rp2350 rp2040; do
	for set in pass purpose; do
		log=$tmp/$part.$set.log
		if [ "$set" = pass ]; then
			GYR=$gyr sh "$st" --dry-run -t 2 -P "$part" -l "$log" >"$tmp/out" 2>&1
		else
			# shellcheck disable=SC2086
			GYR=$gyr sh "$st" --dry-run -x 2 -f -t 2 -P "$part" -l "$log" $purpose >"$tmp/out" 2>&1
		fi || {
			no "selftest.sh --dry-run -P $part ($set) failed:"
			cat "$tmp/out"
			continue
		}
		grep -v '^#' "$dir/tests.txt" | while read -r name at parts; do
			[ -n "$name" ] || continue
			case $at in
			h* | f*) [ "$set" = purpose ] || continue ;;
			*) [ "$set" = pass ] || [ "$name" = baseline ] || continue ;;
			esac
			n=$(printf '%-9s' "$name")
			case $name/$at/" $parts " in
			baseline/*) grep -q "^baseline  back after [0-9.]* s" "$tmp/out" || echo "no baseline line" ;;
			*/h*/*" $part "*) grep -q "^$n pass: back after [0-9.]* s: stopped after check ${at#h} (it hung, faulted or trapped), as it should$" "$tmp/out" ||
				echo "$name not read as stopped after check ${at#h}" ;;
			*/f*/*" $part "*) grep -q "^$n pass: back after [0-9.]* s: check ${at#f} failed (GPIO25 blinked ${at#f}), as it should$" "$tmp/out" ||
				echo "$name not read as check ${at#f} failed" ;;
			*" $part "*) grep -q "^$n pass: " "$tmp/out" || echo "$name did not pass" ;;
			*) grep -q "^$n skipped: not for the $part" "$tmp/out" || echo "$name not skipped" ;;
			esac
		done >"$tmp/miss"
		[ ! -s "$tmp/miss" ] || { no "selftest.sh --dry-run -P $part ($set): $(tr '\n' ';' <"$tmp/miss")"; cat "$tmp/out"; }
		n=$(grep -c "^[a-z_]* *pass" "$tmp/out")
		grep -q "^selftest: $n passed, 0 failed$" "$tmp/out" ||
			{ no "selftest.sh --dry-run -P $part ($set): no summary of $n passes"; cat "$tmp/out"; }
		x=5
		[ "$set" = pass ] || x=2
		head -n 1 "$log" | grep -q "^# test/hw/selftest.sh -P $part, .*, --dry-run -x $x$" &&
			[ "$(grep -c . "$log")" -eq "$(grep -c "^[a-z]" "$tmp/out")" ] ||
			{ no "the -P $part ($set) log is not the run's lines:"; cat "$log"; }
	done
done

# 2b. A table that expects hang and fail to pass at 2 s: each read as
# what it did, and the run goes on.
sed 's/^hang  *h2 /hang        2  /; s/^fail  *f3 /fail        2  /' "$dir/tests.txt" >"$tmp/table"
if GYR=$gyr GYR_SELFTEST_TABLE=$tmp/table sh "$st" --dry-run -x 2 -t 2 hang fail >"$tmp/out" 2>&1; then
	no "a hang and a failure passed"
fi
grep -q "^hang      FAIL: back after [0-9.]* s: stopped after check 2 (it hung, faulted or trapped), expected 1 ± 1 s$" "$tmp/out" &&
	grep -q "^fail      FAIL: back after [0-9.]* s: check 3 failed (GPIO25 blinked 3), expected 1 ± 1 s$" "$tmp/out" &&
	grep -q "^selftest: 0 passed, 2 failed$" "$tmp/out" || { no "hang and fail not read:"; cat "$tmp/out"; }

# 2c. A test that does not come back stops the run, and the tests it did
# not reach are named: hang on the RP2040 (no delayed reboot there), then
# lang, planned after it.
{
	grep -v '^hang \|^lang ' "$dir/tests.txt"
	echo "hang        2    rp2040"
	echo "lang        2    rp2040"
} >"$tmp/table2"
if GYR=$gyr GYR_SELFTEST_TABLE=$tmp/table2 sh "$st" --dry-run -t 2 -P rp2040 hang lang >"$tmp/out" 2>&1; then
	no "a run that stopped passed"
fi
grep -q "^hang      FAIL: no reboot within " "$tmp/out" &&
	grep -q "^selftest: not run: lang$" "$tmp/out" &&
	grep -q "^selftest: 0 passed, 1 failed, stopped at a test that did not come back$" "$tmp/out" ||
	{ no "the test not reached is not named:"; cat "$tmp/out"; }

# 3. Expect 3 s instead of 2. Both durations must come from the simulated
# reboot, to the millisecond, even if the host starts polling late.
sed 's/^pio  *2 /pio         3 /; s/^lang  *2 /lang        3 /' "$dir/tests.txt" >"$tmp/table3"
if GYR=$gyr GYR_SELFTEST_TABLE=$tmp/table3 sh "$st" --dry-run -t 0.0001 pio lang >"$tmp/out" 2>&1; then
	no "incorrect reboot times passed"
fi
[ "$(grep -c "^[a-z]* *FAIL: took 0[.]400 s, expected 0[.]6 ± 2e-05 s$" "$tmp/out")" -eq 2 ] &&
	grep -q "^selftest: 0 passed, 2 failed$" "$tmp/out" || { no "no FAIL: took for pio and lang:"; cat "$tmp/out"; }

# 4. The refusals.
GYR=$gyr sh "$st" --dry-run fail >"$tmp/out" 2>&1 && no "fail without -f ran"
grep -q "fail stops on purpose; give -f to run it (after the others)" "$tmp/out" || { no "no -f refusal:"; cat "$tmp/out"; }
GYR=$gyr sh "$st" --dry-run nosuch >"$tmp/out" 2>&1 && no "an unknown test ran"
grep -q "no test nosuch in" "$tmp/out" || { no "no unknown-test refusal:"; cat "$tmp/out"; }
GYR=$gyr GYR_SELFTEST_WAIT=1 sh "$st" -d "$tmp/nodrive" -l "$tmp/none.log" >"$tmp/out" 2>&1 && no "no drive passed"
grep -q "no RP2350 drive (looked at $tmp/nodrive for 1 s): hold BOOTSEL" "$tmp/out" ||
	{ no "no 'no RP2350 drive':"; cat "$tmp/out"; }
[ ! -f "$tmp/none.log" ] || no "a run without a drive wrote its log"

[ "$fail" -eq 0 ] && echo "selftest/run.sh: ok"
exit "$fail"
