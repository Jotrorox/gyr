#!/bin/sh
# The profiler's own overhead (docs/prof.md §7, task 84's Done line: under
# 3 %): test/prof/lines.gyr built plain and as a profiling image (gyr build
# --prof, the source and rate as gyr prof's), each run RUNS times, the two
# interleaved so that a burst of other work falls on both, each run's wall
# clock taken by bench/simd/wall.c (built with this machine's cc); the best
# of each, and the profiled run's samples (its stderr's end line) and the
# rate the kernel gave. Natively only: the host is this machine's.
#
# usage: sh test/prof/overhead.sh GYR ROOT
# env: SOURCE (timer or perf; default the host's), RATE (Hz, default 1000),
#      ROUNDS (the line counter's rounds, default 60000), RUNS (default 15),
#      CC (cc), MACHINE (the machine's name in the results, default uname's),
#      UPDATE=1 writes the line into test/prof/results.md.
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
runs=${RUNS:-15}
rounds=${ROUNDS:-60000}
rate=${RATE:-1000}
cc=${CC:-cc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-profov.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case "$(uname -s) $(uname -m)" in
"Darwin arm64") host=macos-aarch64 src=${SOURCE:-timer} ;;
"Linux aarch64") host=linux-aarch64 src=${SOURCE:-perf} ;;
"Linux x86_64") host=linux-x86_64 src=${SOURCE:-perf} ;;
*)
	echo "prof overhead: skipped (no host for this machine)"
	exit 0
	;;
esac
machine=${MACHINE:-$(uname -srm)}

"$cc" -O2 -o "$tmp/wall" "$root/bench/simd/wall.c" || exit 1
"$gyr" build --host "$host" "$root/test/prof/lines.gyr" -o "$tmp/plain" >/dev/null || exit 1
"$gyr" build --host "$host" --prof --source "$src" --rate "$rate" "$root/test/prof/lines.gyr" \
	-o "$tmp/prof" >/dev/null || exit 1

# the samples of one profiled run: refused, or its end line
"$tmp/prof" "$rounds" >/dev/null 2>"$tmp/err"
if grep -q '^gyr: prof refused' "$tmp/err"; then
	echo "prof overhead: $host $src: skipped (the source was refused here: $(sed -n 's/^gyr: prof refused //p' "$tmp/err"))"
	exit 0
fi
set -- $(sed -n 's/^gyr: prof end //p' "$tmp/err")
samples=$((0x$1))
cpu_us=$((0x$3))
event=$(sed -n 's/^gyr: prof begin 1 [0-9a-f]* \([0-9a-f]*\) .*/\1/p' "$tmp/err")
case $src:$event in
timer:*) ev=ITIMER_PROF ;;
perf:0) ev=cycles ;;
perf:1) ev="cycles (user)" ;;
perf:2) ev=cpu-clock ;;
perf:3) ev="cpu-clock (user)" ;;
*) ev="?" ;;
esac

: >"$tmp/times"
r=0
while [ "$r" -lt "$runs" ]; do
	echo "P $("$tmp/wall" 1 /dev/null /bin/sh -c "'$tmp/plain' $rounds 2>/dev/null")" >>"$tmp/times"
	echo "Q $("$tmp/wall" 1 /dev/null /bin/sh -c "'$tmp/prof' $rounds 2>/dev/null")" >>"$tmp/times"
	r=$((r + 1))
done
best() { grep "^$1 " "$tmp/times" | sort -k2n | head -n 1 | cut -d' ' -f2; }
median() { grep "^$1 " "$tmp/times" | sort -k2n | awk '{ l[NR] = $2 } END { print l[int((NR + 1) / 2)] }'; }
p=$(best P)
q=$(best Q)
pm=$(median P)
qm=$(median Q)
pct=$(awk -v p="$p" -v q="$q" 'BEGIN { printf "%+.2f", (q / p - 1) * 100 }')
pctm=$(awk -v p="$pm" -v q="$qm" 'BEGIN { printf "%+.2f", (q / p - 1) * 100 }')
persec=$(awk -v n="$samples" -v us="$cpu_us" 'BEGIN { printf "%d", us ? n * 1e6 / us : 0 }')
verdict=$(awk -v p="$p" -v q="$q" 'BEGIN { print (((q / p - 1) * 100 < 3) ? "PASS" : "MISS") }')
line="| $machine | $host | $src $ev at $rate Hz | $samples ($persec a second) | $p s | $q s | $pct % | $pctm % | $verdict |"
echo "prof overhead: $host $src $ev: plain $p s, profiled $q s (best of $runs), $pct % (medians $pctm %), $samples samples, $persec a second: $verdict"

if [ "${UPDATE:-0}" = 1 ]; then
	res=$root/test/prof/results.md
	key="| $machine | $host | $src $ev at $rate Hz |"
	if [ -f "$res" ] && grep -qF "$key" "$res"; then
		awk -v key="$key" -v line="$line" 'index($0, key) == 1 { print line; next } { print }' "$res" >"$tmp/res"
	else
		cat "$res" >"$tmp/res"
		echo "$line" >>"$tmp/res"
	fi
	cp "$tmp/res" "$res"
	echo "UPDATED test/prof/results.md"
fi
[ "$verdict" = PASS ]
