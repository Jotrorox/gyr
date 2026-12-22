#!/bin/sh
# The self-tests on a board connected by USB alone (docs/hw.md §15,
# test/hw/README.md): each test of test/hw/selftest/tests.txt is flashed
# by copy to the boot ROM's drive and checks itself on the part; one that
# passes reboots into BOOTSEL a known time after its start, so the drive
# comes back. One that does not pass comes back too, at a time that says
# how far it got (docs/hw.md §15.2): 8 + n s after its start when it hung,
# faulted or trapped after check n held (the watchdog brings it back; the
# RP2350 only), 20 + n s when check n failed (it blinked n on GPIO25
# meanwhile). For each test this script waits for the drive, runs gyr
# flash (which returns when the drive has gone), times the drive's return
# with test/hw/selftest_wait.c's clock and reads it against the table:
#
#   baseline  back after 2.731 s (copy, reboot, USB and mount: taken off the others)
#   timer     pass: 6.014 s after its start (expected 6 ± 1.0 s)
#   uart      FAIL: took 3.402 s, expected 2 ± 1.0 s
#   fpu       FAIL: back after 12.003 s: stopped after check 4 (it hung, faulted or trapped), expected 4 ± 1.0 s
#   accel     FAIL: back after 24.010 s: check 4 failed (GPIO25 blinked 4), expected 3 ± 1.0 s
#   dma       FAIL: no reboot within 45.7 s (the board is stuck in the test: hold BOOTSEL and plug it in again)
#
# The baseline, which reboots at once, always runs first: what the copy,
# the boot ROM's reboot, USB enumeration and the host's mount cost is its
# time, taken off every other test's. The run stops at the first test that
# does not come back at all, and names the tests it did not reach (the board is then in that program until
# someone holds BOOTSEL: a hang on the RP2040, whose boot ROM has no
# delayed reboot). The tests that stop on purpose (tests.txt's hN and fN:
# hang, trap, rcp, fail) run only with -f, after the others; coming back
# as their entry says is their pass. A run on a board appends its lines to
# test/hw/PART/selftest.board.log (-l LOG elsewhere); nothing else writes
# that file.
#
# --dry-run: a fake drive in a temporary directory and a fake board behind
# it: each image copied there runs on the simulator (gyr sim FILE.uf2),
# the drive goes, and comes back 0.2 s plus the simulated time of the
# reboot into BOOTSEL divided by -x SCALE (default 5) later, or never;
# the expected times and the tolerance are divided by SCALE too. Nothing
# is logged unless -l names a log. test/hw/selftest/run.sh runs it so.
#
# usage: test/hw/selftest.sh [-P PART] [-d DRIVE] [-t SECONDS] [-l LOG] [-f] [--dry-run [-x SCALE]] [TEST...]
#        -P: rp2350 (default) or rp2040; -d: the drive's mount point (else
#        GYR_DRIVE, else /Volumes/VOLUME, /media/$USER/VOLUME or
#        /run/media/$USER/VOLUME); -t: the tolerance (default 1.0 s);
#        -f: the tests that stop on purpose too, last. GYR: the gyr
#        binary (default build/gyr), CC: the C compiler (default cc),
#        GYR_SELFTEST_WAIT: how long to wait for the drive at first
#        (default 30 s), GYR_SELFTEST_TABLE: another table of the same
#        tests (test/hw/selftest/run.sh's, to see how a time is read).
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
gyr=${GYR:-$root/build/gyr}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/hw/selftest
part=rp2350
drive=${GYR_DRIVE:-}
tol=1.0
log=
with_fail=0
dry=0
scale=5
margin=10
# when a test that did not pass comes back (docs/hw.md §15.2): after a
# hang, fault or trap after check n, hung_s + n seconds (n at most 8); after
# check n failed, failed_s + n (n at most 15)
hung_s=8
failed_s=20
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
table=${GYR_SELFTEST_TABLE:-$dir/tests.txt}
for t in "$@"; do
	grep -q "^$t " "$table" || { echo "selftest.sh: no test $t in $table" >&2; exit 2; }
	case $(awk -v t="$t" '$1 == t { print $2 }' "$table") in
	h* | f*) [ "$with_fail" -eq 1 ] ||
		{ echo "selftest.sh: $t stops on purpose; give -f to run it (after the others)" >&2; exit 2; } ;;
	esac
done
sel=$*
want() {
	[ "$1" = baseline ] && return 0
	case $2 in h* | f*) [ "$with_fail" -eq 1 ] || return 1 ;; esac
	[ -z "$sel" ] && return 0
	case " $sel " in *" $1 "*) return 0 ;; esac
	return 1
}
plan=$(grep -v '^#' "$table" | while read -r name at parts; do
	[ -n "$name" ] || continue
	case $at in (h* | f*) continue ;; esac
	if want "$name" "$at"; then echo "$name $at $parts"; fi
done
grep -v '^#' "$table" | while read -r name at parts; do
	case $at in (h* | f*) if want "$name" "$at"; then echo "$name $at $parts"; fi ;; esac
done)

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-selftest.XXXXXX") || exit 2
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
		"$gyr" sim "$tmp/board.uf2" --target "$part" --until 40s >"$tmp/board.out" 2>&1
		ms=$(sed -n 's/^bootsel .* at [0-9]* (\([0-9.]*\) \([mu]*s\)).*/\1 \2/p' "$tmp/board.out" |
			awk '{ v = $1; if ($2 == "s") v *= 1000; if ($2 == "us") v /= 1000; printf "%d\n", v }')
		# Publish the simulated duration with the returning drive. A late
		# start of the host's poll can otherwise change the check number.
		rm -rf "$tmp/next"
		if [ -n "$ms" ]; then
			info "$tmp/next"
			delay=$((200 + ms / scale))
			printf '%d.%03d\n' $((delay / 1000)) $((delay % 1000)) >"$tmp/next/elapsed"
		fi
		t0=$("$wait_bin" now)
		rm -rf "$drive"
		[ -n "$ms" ] || continue
		"$wait_bin" at $((t0 + delay)) "$tmp/next" "$drive"
	done
}
if [ "$dry" -eq 1 ]; then
	drive=$tmp/$vol
	info "$drive"
	fake_board &
	board=$!
fi

# The drive: where it is mounted once it is there.
first=${GYR_SELFTEST_WAIT:-30}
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
[ -z "$log" ] || echo "# test/hw/selftest.sh -P $part, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$gyr" --version 2>/dev/null | head -n 1)$([ "$dry" -eq 1 ] && echo ", --dry-run -x $scale")" >>"$log"
target=
[ "$part" = rp2350 ] || target="--target $part"

# how long gyr flash waits for the drive to go: a board's boot ROM takes
# it at once; --dry-run's fake board only once the simulator has run the
# test, which a sanitizer build (DEBUG=1) can take past 30 s for
uf2_ms=30000
[ "$dry" -eq 1 ] && uf2_ms=300000
base=0
passed=0
failed=0
stuck=0
echo "$plan" >"$tmp/plan"
: >"$tmp/done"
while read -r name at parts; do
	echo "$name" >>"$tmp/done"
	case " $parts " in
	*" $part "*) ;;
	*) logged "$(printf '%-9s skipped: not for the %s' "$name" "$part")"; continue ;;
	esac
	# shellcheck disable=SC2086
	if ! (cd "$tmp" && GYR_UF2_TIMEOUT_MS=$uf2_ms "$gyr" flash $target --drive "$drive" "$dir/$name") \
		>"$tmp/flash.out" 2>&1; then
		cat "$tmp/flash.out"
		logged "$(printf '%-9s FAIL: gyr flash failed (above); stopped' "$name")"
		failed=$((failed + 1))
		break
	fi
	# the latest a test comes back: a failed check 15
	if [ "$name" = baseline ]; then
		limit=30
	else
		limit=$(echo "$base $failed_s $margin $scale" | awk '{ printf "%.1f", $1 + ($2 + 15 + $3) / $4 }')
	fi
	ms=$(echo "$limit" | awk '{ printf "%d", $1 * 1000 }')
	if ! got=$("$wait_bin" back "$ms" "$drive"); then
		logged "$(printf '%-9s FAIL: no reboot within %s s (the board is stuck in the test: hold BOOTSEL and plug it in again)' "$name" "$limit")"
		failed=$((failed + 1))
		stuck=1
		break
	fi
	s=${got%% *}
	drive=${got#* }
	if [ "$dry" -eq 1 ]; then
		read -r s <"$drive/elapsed" || exit 1
	fi
	if [ "$name" = baseline ]; then
		base=$s
		logged "$(printf '%-9s back after %s s (copy, reboot, USB and mount: taken off the others)' "$name" "$s")"
		continue
	fi
	# the time read (docs/hw.md §15.3): d after the start, D unscaled; a
	# stop after check n within half a second of hung + n, a failed check
	# n of failed + n
	line=$(echo "$s $base $at $tol $scale $hung_s $failed_s" | awk '{
		d = $1 - $2; at = $3; t = $4 / $5; D = d * $5
		why = ""; got = ""
		n = int(D - $6 + 0.5)
		if (n >= 0 && n <= 8 && D - $6 - n < 0.5 && n - (D - $6) < 0.5) {
			got = "h" n
			why = n ? "stopped after check " n " (it hung, faulted or trapped)" : "stopped before check 1 (it hung, faulted or trapped)"
		}
		n = int(D - $7 + 0.5)
		if (n >= 1 && n <= 15 && D - $7 - n < 0.5 && n - (D - $7) < 0.5) {
			got = "f" n
			why = "check " n " failed (GPIO25 blinked " n ")"
		}
		if (at ~ /^[hf]/) {
			if (got == at)
				printf "pass: back after %.3f s: %s, as it should", d, why
			else if (why != "")
				printf "FAIL: back after %.3f s: %s, expected %s", d, why, at
			else
				printf "FAIL: took %.3f s, expected %s", d, at
		} else {
			want = at / $5
			if (d >= want - t && d <= want + t)
				printf "pass: %.3f s after its start (expected %g ± %g s)", d, want, t
			else if (why != "")
				printf "FAIL: back after %.3f s: %s, expected %g ± %g s", d, why, want, t
			else
				printf "FAIL: took %.3f s, expected %g ± %g s", d, want, t
		} }')
	logged "$(printf '%-9s %s' "$name" "$line")"
	case $line in pass*) passed=$((passed + 1)) ;; *) failed=$((failed + 1)) ;; esac
done <"$tmp/plan"
# every test of the plan reached, or named as not run (a stop above)
left=$(awk '{ print $1 }' "$tmp/plan" | grep -vxF -f "$tmp/done" | tr '\n' ' ' | sed 's/ $//')
[ -z "$left" ] || logged "selftest: not run: $left"
logged "selftest: $passed passed, $failed failed$([ "$stuck" -eq 1 ] && echo ", stopped at a test that did not come back")"
[ "$failed" -eq 0 ] && [ -z "$left" ]
