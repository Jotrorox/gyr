#!/bin/sh
# The self-tests on a board connected by USB alone (docs/hw.md §15,
# test/hw/README.md): each test of test/hw/selftest/tests.txt is flashed
# by copy to the boot ROM's drive and checks itself on the part; one that
# passes reboots into BOOTSEL a known time after its start, so the drive
# comes back; one that fails never does, and blinks its check's number on
# GPIO25. For each test this script waits for the drive, runs mote flash
# (which returns when the drive has gone), times the drive's return with
# test/hw/selftest_wait.c's clock and compares it with the table's time:
#
#   baseline  back after 2.731 s (copy, reboot, USB and mount: taken off the others)
#   timer     pass: 6.014 s after its start (expected 6 ± 1.0 s)
#   uart      FAIL: took 3.402 s, expected 2 ± 1.0 s
#   dma       FAIL: no reboot within 15.7 s (the board is stuck in the test: hold BOOTSEL and plug it in again)
#
# The baseline, which reboots at once, always runs first: what the copy,
# the boot ROM's reboot, USB enumeration and the host's mount cost is its
# time, taken off every other test's. The run stops at the first test that
# does not come back (the board is then in that program until someone
# holds BOOTSEL). The test that fails on purpose (fail: blinks 3, never
# reboots) runs only with -f, last; that it does not come back is its
# pass. A run on a board appends its lines to
# test/hw/PART/selftest.board.log (-l LOG elsewhere); nothing else writes
# that file.
#
# --dry-run: a fake drive in a temporary directory and a fake board behind
# it: each image copied there runs on the simulator (mote sim FILE.uf2),
# the drive goes, and comes back 0.2 s plus the simulated time of the
# reboot into BOOTSEL divided by -x SCALE (default 5) later, or never;
# the expected times and the tolerance are divided by SCALE too. Nothing
# is logged unless -l names a log. test/hw/selftest/run.sh runs it so.
#
# usage: test/hw/selftest.sh [-P PART] [-d DRIVE] [-t SECONDS] [-l LOG] [-f] [--dry-run [-x SCALE]] [TEST...]
#        -P: rp2350 (default) or rp2040; -d: the drive's mount point (else
#        MOTE_DRIVE, else /Volumes/VOLUME, /media/$USER/VOLUME or
#        /run/media/$USER/VOLUME); -t: the tolerance (default 1.0 s);
#        -f: the failing test too, last. MOTE: the mote binary (default
#        ./mote), CC: the C compiler (default cc), MOTE_SELFTEST_WAIT: how
#        long to wait for the drive at first (default 30 s).
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mote=${MOTE:-$root/mote}
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
dir=$root/test/hw/selftest
part=rp2350
drive=${MOTE_DRIVE:-}
tol=1.0
log=
with_fail=0
dry=0
scale=5
margin=10
usage() {
	echo "usage: $0 [-P rp2350|rp2040] [-d DRIVE] [-t SECONDS] [-l LOG] [-f] [--dry-run [-x SCALE]] [TEST...]" >&2
	exit 2
}
n=$#
i=0
while [ "$i" -lt "$n" ]; do
	a=$1
	shift
	if [ "$a" = --dry-run ]; then dry=1; else set -- "$@" "$a"; fi
	i=$((i + 1))
done
while getopts P:d:t:l:fx: o; do
	case $o in
	P) part=$OPTARG ;;
	d) drive=$OPTARG ;;
	t) tol=$OPTARG ;;
	l) log=$OPTARG ;;
	f) with_fail=1 ;;
	x) scale=$OPTARG ;;
	*) usage ;;
	esac
done
shift $((OPTIND - 1))
case $part in
rp2350) vol=RP2350 ;;
rp2040) vol=RPI-RP2 ;;
*) echo "selftest.sh: -P is rp2350 or rp2040, not $part" >&2; exit 2 ;;
esac
[ "$dry" -eq 1 ] || scale=1
[ "$dry" -eq 1 ] || [ -n "$log" ] || log=$root/test/hw/$part/selftest.board.log

# The tests to run, in the table's order: the baseline first, the failing
# test last and only with -f; each line "NAME AT PARTS...".
table=$dir/tests.txt
for t in "$@"; do
	grep -q "^$t " "$table" || { echo "selftest.sh: no test $t in $table" >&2; exit 2; }
	[ "$t" != fail ] || [ "$with_fail" -eq 1 ] ||
		{ echo "selftest.sh: fail never comes back; give -f to run it (last)" >&2; exit 2; }
done
sel=$*
want() {
	case $1 in
	baseline) return 0 ;;
	fail) return "$((1 - with_fail))" ;;
	esac
	[ -z "$sel" ] && return 0
	case " $sel " in *" $1 "*) return 0 ;; esac
	return 1
}
plan=$(grep -v '^#' "$table" | while read -r name at parts; do
	[ -n "$name" ] || continue
	if want "$name"; then echo "$name $at $parts"; fi
done)

tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-selftest.XXXXXX") || exit 2
board=
cleanup() {
	: >"$tmp/stop"
	[ -z "$board" ] || reap "$board" 30 >/dev/null 2>&1
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
. "$root/test/timeout.sh"
wait_bin=$tmp/selftest_wait
${CC:-cc} -std=c11 -O2 -o "$wait_bin" "$here/selftest_wait.c" ||
	{ echo "selftest.sh: cannot build test/hw/selftest_wait.c" >&2; exit 2; }

# --dry-run's board: takes each whole .uf2 file copied to the drive, runs
# it on the simulator, then takes the drive away and brings it back when
# the program would reboot into BOOTSEL (scaled), or never.
info() {
	mkdir -p "$1"
	printf 'UF2 Bootloader v1.0\nModel: Raspberry Pi %s\nBoard-ID: %s\n' "$part" "$vol" >"$1/INFO_UF2.TXT"
}
fake_board() {
	while [ ! -f "$tmp/stop" ]; do
		f=$(ls "$drive"/*.uf2 2>/dev/null | head -n 1)
		if [ -z "$f" ]; then
			"$wait_bin" sleep 50
			continue
		fi
		s1=$(wc -c <"$f")
		"$wait_bin" sleep 50
		s2=$(wc -c <"$f")
		[ "$s1" -gt 0 ] && [ "$s1" -eq "$s2" ] && [ $((s1 % 512)) -eq 0 ] || continue
		mv "$f" "$tmp/board.uf2"
		"$mote" sim "$tmp/board.uf2" --target "$part" --until 10s >"$tmp/board.out" 2>&1
		ms=$(sed -n 's/^bootsel .* at [0-9]* (\([0-9.]*\) \([mu]*s\)).*/\1 \2/p' "$tmp/board.out" |
			awk '{ v = $1; if ($2 == "s") v *= 1000; if ($2 == "us") v /= 1000; printf "%d\n", v }')
		rm -rf "$drive"
		[ -n "$ms" ] || continue
		"$wait_bin" sleep $((200 + ms / scale))
		info "$drive"
	done
}
if [ "$dry" -eq 1 ]; then
	drive=$tmp/$vol
	info "$drive"
	fake_board &
	board=$!
fi

# The drive: where it is mounted once it is there.
first=${MOTE_SELFTEST_WAIT:-30}
if [ -n "$drive" ]; then
	places=$drive
	got=$("$wait_bin" back $((first * 1000)) "$drive")
else
	places="/Volumes/$vol /media/${USER:-$(id -un)}/$vol /run/media/${USER:-$(id -un)}/$vol"
	# shellcheck disable=SC2086
	got=$("$wait_bin" back $((first * 1000)) $places)
fi || {
	echo "selftest.sh: no $vol drive (looked at $places for $first s): hold BOOTSEL while plugging the board in, or give -d DRIVE" >&2
	exit 1
}
drive=${got#* }
echo "selftest: the $part's drive at $drive"
logged() {
	echo "$1"
	[ -z "$log" ] || echo "$1" >>"$log"
}
[ -z "$log" ] || echo "# test/hw/selftest.sh -P $part, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$mote" --version 2>/dev/null | head -n 1)$([ "$dry" -eq 1 ] && echo ", --dry-run -x $scale")" >>"$log"
target=
[ "$part" = rp2350 ] || target="--target $part"

base=0
passed=0
failed=0
stuck=0
echo "$plan" >"$tmp/plan"
while read -r name at parts; do
	case " $parts " in
	*" $part "*) ;;
	*) logged "$(printf '%-9s skipped: not for the %s' "$name" "$part")"; continue ;;
	esac
	# shellcheck disable=SC2086
	if ! (cd "$tmp" && MOTE_UF2_TIMEOUT_MS=30000 "$mote" flash $target --drive "$drive" "$dir/$name") \
		>"$tmp/flash.out" 2>&1; then
		cat "$tmp/flash.out"
		logged "$(printf '%-9s FAIL: mote flash failed (above); stopped' "$name")"
		failed=$((failed + 1))
		break
	fi
	if [ "$name" = baseline ]; then
		limit=30
	elif [ "$at" = - ]; then
		limit=$(echo "$base $margin $scale" | awk '{ printf "%.1f", $1 + $2 / $3 }')
	else
		limit=$(echo "$base $at $margin $scale" | awk '{ printf "%.1f", $1 + ($2 + $3) / $4 }')
	fi
	ms=$(echo "$limit" | awk '{ printf "%d", $1 * 1000 }')
	if ! got=$("$wait_bin" back "$ms" "$drive"); then
		if [ "$name" = fail ]; then
			logged "$(printf '%-9s pass: no reboot within %s s, as it should (GPIO25 blinks 3; hold BOOTSEL and plug the board in again)' "$name" "$limit")"
			passed=$((passed + 1))
		else
			logged "$(printf '%-9s FAIL: no reboot within %s s (the board is stuck in the test: hold BOOTSEL and plug it in again)' "$name" "$limit")"
			failed=$((failed + 1))
		fi
		stuck=1
		break
	fi
	s=${got%% *}
	drive=${got#* }
	if [ "$name" = baseline ]; then
		base=$s
		logged "$(printf '%-9s back after %s s (copy, reboot, USB and mount: taken off the others)' "$name" "$s")"
		continue
	fi
	if [ "$at" = - ]; then
		logged "$(printf '%-9s FAIL: came back after %s s; it must never reboot' "$name" "$s")"
		failed=$((failed + 1))
		continue
	fi
	line=$(echo "$s $base $at $tol $scale" | awk '{
		d = $1 - $2; want = $3 / $5; t = $4 / $5
		if (d >= want - t && d <= want + t)
			printf "pass: %.3f s after its start (expected %g ± %g s)", d, want, t
		else
			printf "FAIL: took %.3f s, expected %g ± %g s", d, want, t }')
	logged "$(printf '%-9s %s' "$name" "$line")"
	case $line in pass*) passed=$((passed + 1)) ;; *) failed=$((failed + 1)) ;; esac
done <"$tmp/plan"
logged "selftest: $passed passed, $failed failed$([ "$stuck" -eq 1 ] && echo ", stopped at a test that did not come back")"
[ "$failed" -eq 0 ]
