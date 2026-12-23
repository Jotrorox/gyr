#!/bin/sh
# gyr bench on the AArch64 hosts (docs/tools.md §2.9), against goldens,
# with the fake counter (GYR_BENCH_FAKE): the images are built and run,
# only the ticks are made up, so the rows are the same on every machine.
# Each step runs in a copy of this directory under $TMPDIR, where
# .gyr/bench/last.txt lands: timing.gyr (an ok bench and a noisy one),
# --diff with no last run, then against it, --json, a program benched
# whole, the failures (a trap, a hang at --until), and proj/ with no PATH
# (its gyr.toml names macos-aarch64 and [bench]). Each against
# CASE.HOST.expected in the golden runner's format. A host runs natively
# when it is this machine, linux-aarch64 else in the container
# GYR_CONTAINER names (docs/host.md §10); a host that can run neither way
# is skipped with a line. The cases are golden `gyr check` cases as well.
#
# usage: sh test/bench/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/bench
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-bench.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# A failure inside a timed batch must stop the speed check, even if
# warming the cache and every subsequent invocation would succeed.
mkdir -p "$tmp/bench" "$tmp/std/hal/devices/sample" "$tmp/test/hw/attiny85/accept"
cp "$root/bench/check.sh" "$tmp/bench/"
cat >"$tmp/fake-gyr" <<'EOF'
#!/bin/sh
if [ "$1" = device ]; then echo "sample device"; exit 0; fi
if [ "$2" = src/main.gyr ]; then
	if [ -f warm ] && [ ! -f failed ]; then
		touch failed
		echo 'timed check failed' >&2
		exit 1
	fi
	touch warm
fi
EOF
# A deterministic clock for each target. Git for Windows also lacks time.
cat >"$tmp/time" <<'EOF'
#!/bin/sh
[ "$1" = -p ] || exit 2
shift
"$@" || exit $?
echo x >>batches
case $(wc -l <batches | tr -d ' ') in
1|3|5|7) seconds=1.20 ;;
2) seconds=1.08 ;;
4) seconds=1.02 ;;
6) seconds=0.90 ;;
*) seconds=0.96 ;;
esac
echo "real $seconds" >&2
EOF
chmod +x "$tmp/fake-gyr" "$tmp/time"
tools=$tmp
case $tools in [A-Za-z]:/*) tools=$(cygpath -u "$tmp") ;; esac
PATH="$tools:$PATH" GYR="$tools/fake-gyr" sh "$tmp/bench/check.sh" >"$tmp/log" 2>&1
if [ "$?" -ne 2 ] || ! grep -q 'timed check failed' "$tmp/log"; then
	echo "FAIL bench/check.sh missed a failed timed check"
	cat "$tmp/log"
	exit 1
fi

# Each batch checks three times. The fastest costs 300 ms per check and
# the two middle samples cost 340 and 360 ms. Check both sides of the gate.
expect=0
for limit in 300 299; do
	: >"$tmp/test/hw/attiny85/accept/batches"
	PATH="$tools:$PATH" GYR="$tools/fake-gyr" LIMIT_MS=$limit sh "$tmp/bench/check.sh" >"$tmp/log" 2>&1
	if [ "$?" -ne "$expect" ] ||
	   [ "$(grep -c ' 300 ms  (median 350 ms)$' "$tmp/log")" -ne 2 ]; then
		echo "FAIL bench/check.sh with a $limit ms limit"
		cat "$tmp/log"
		exit 1
	fi
	expect=1
done

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
esac

fail=0
ran=0
quiet=30000,29800,30400,30000,30100,60000,59000,60000,60000,61000
noisy=30000,29800,30400,30000,30100,60000,55000,60000,60000,61000
later=30500,30500,30500,30500,30500,50000,50000,50000,50000,50000

# golden NAME DIR CMD...: CMD run in DIR, against $here/NAME
golden() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 600 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$here/$name" ] || ! cmp -s "$here/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/$name"
			echo "UPDATED test/bench/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/bench/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64; do
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${GYR_CONTAINER:-}" ]; }; then
		echo "bench: $h skipped: not this machine${GYR_CONTAINER:+ (GYR_CONTAINER runs Linux images only)}"
		continue
	fi
	w=$tmp/$h
	mkdir -p "$w"
	cp -R "$here/timing.gyr" "$here/whole.gyr" "$here/fails.gyr" "$here/proj" "$w/"
	golden "timing.$h.expected" "$w" env GYR_BENCH_FAKE=$noisy "$gyr" bench --host "$h" timing.gyr
	golden "diff.$h.expected" "$w" sh -c "GYR_BENCH_FAKE=$quiet '$gyr' bench --host $h --diff timing.gyr &&
		cat .gyr/bench/last.txt &&
		GYR_BENCH_FAKE=$later '$gyr' bench --host $h --diff --runs 5 timing.gyr"
	golden "json.$h.expected" "$w" env GYR_BENCH_FAKE=$quiet "$gyr" bench --host "$h" --diff --json timing.gyr
	golden "invalid_pct.expected" "$w" "$gyr" bench --host "$h" --check-regression 101 whole.gyr
	golden "few_runs.expected" "$w" "$gyr" bench --host "$h" --runs 4 --check-regression 0 whole.gyr
	golden "missing.$h.expected" "$w" env GYR_BENCH_FAKE=$quiet "$gyr" bench --host "$h" --check-regression 5 whole.gyr
	golden "whole.$h.expected" "$w" env GYR_BENCH_FAKE=$quiet "$gyr" bench --host "$h" whole.gyr
	# The second smallest of ten is the 95% lower bound. At +5% it
	# passes even when the median is slower; one tick above it fails.
	cp "$w/.gyr/bench/last.txt" "$w/base"
	for tick in 31500 31501; do
		golden "gate$tick.$h.expected" "$w" env GYR_BENCH_FAKE=32000,31000,$tick,32000,32000,32000,32000,32000,32000,32000 \
			"$gyr" bench --host "$h" --runs 10 --check-regression 5 --json whole.gyr
		if ! cmp "$w/base" "$w/.gyr/bench/last.txt"; then
			echo "FAIL bench gate changed the baseline"
			fail=$((fail + 1))
		fi
	done
	golden "fails.$h.expected" "$w" env GYR_BENCH_FAKE=$quiet "$gyr" bench --host "$h" --until 1s fails.gyr
	if [ "$h" = macos-aarch64 ]; then
		golden proj.expected "$w/proj" env GYR_BENCH_FAKE=$quiet "$gyr" bench
	fi
done
echo "bench: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
