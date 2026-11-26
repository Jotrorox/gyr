#!/bin/sh
# std's CRC32, ChaCha20 and SHA-256 kernels against the same algorithms in
# portable C under clang -O2 (Phase 4 task 77, bench/kernels/results.md).
#
#   sh bench/kernels/run.sh MOTE ROOT           check: each kernel at its
#                                               small size (1 MB, one pass),
#                                               built and run natively, its
#                                               line against expected/NAME.small
#                                               (and the C side's, with a C
#                                               compiler)
#   sh bench/kernels/run.sh MOTE ROOT compare   both sides at full size, built
#                                               and timed natively, now: the
#                                               table; UPDATE=1 writes it into
#                                               results.md
#
# Each program fills its buffer before its clock starts and times only the
# kernel's passes (os.clock.monotonic_ns, clock_gettime in C), printing its
# result on stdout and `ns N` on stderr; the sizes are on `// BENCH_MB` and
# `// BENCH_REPS` lines, rewritten in a copy for the small size (and -DMB,
# -DREPS for C). compare runs each binary RUNS times (default 7, after one
# warm-up), Mote's and C's alternating, and keeps each one's best; both
# outputs must be the same. A ratio is
# Mote's time / C's: above 1 Mote is slower, and the gate is 1.20. check
# runs on an AArch64 host that is this machine (macOS on Apple silicon,
# Linux on AArch64) and skips with a line elsewhere; ./test/run.sh runs it.
# compare needs clang (CC, default clang) and skips with a line without it;
# ONLY="sha256 crc32" times some kernels.
set -u

mote=$1
root=$2
mode=${3:-check}
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/bench/kernels
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-kernels.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

kernels=${ONLY:-"crc32 chacha20 sha256"}
gate=1.20

host=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") host=macos-aarch64 ;;
"Linux aarch64") host=linux-aarch64 ;;
esac
if [ -z "$host" ]; then
	echo "kernels: skipped: this machine is no AArch64 host (the kernels run natively)"
	exit 0
fi
cc=${CC:-clang}
have_cc=0
command -v "$cc" >/dev/null 2>&1 && have_cc=1

# sized NAME MB REPS OUT.mt: the program with its sizes set
sized() {
	sed -E -e "s|^(const MB: u32 = )[0-9]+( // BENCH_MB)$|\\1$2\\2|" \
		-e "s|^(const REPS: u32 = )[0-9]+( // BENCH_REPS)$|\\1$3\\2|" "$here/$1.mt" >"$4"
	grep -q "= $2 // BENCH_MB" "$4" && grep -q "= $3 // BENCH_REPS" "$4"
}

# build NAME MB REPS: m_NAME (and c_NAME with a C compiler) in $tmp
build() {
	if ! sized "$1" "$2" "$3" "$tmp/$1.mt"; then
		echo "FAIL kernels: $1 has no BENCH_MB or BENCH_REPS line"
		return 1
	fi
	if ! (cd "$tmp" && "$mote" build --host "$host" "$1.mt" -o "m_$1") >"$tmp/build.log" 2>&1; then
		echo "FAIL kernels: $1: Mote does not build"
		sed 's/^/  /' "$tmp/build.log"
		return 1
	fi
	if [ "$have_cc" -eq 1 ] &&
		! "$cc" -std=c11 -O2 -DMB="$2" -DREPS="$3" -o "$tmp/c_$1" "$here/c/$1.c" >"$tmp/build.log" 2>&1; then
		echo "FAIL kernels: $1: C does not build"
		sed 's/^/  /' "$tmp/build.log"
		return 1
	fi
	return 0
}

cp "$here/mote.toml" "$tmp/mote.toml"
fail=0
if [ "$mode" = check ]; then
	n=0
	for k in $kernels; do
		n=$((n + 1))
		build "$k" 1 1 || { fail=$((fail + 1)); continue; }
		for side in m c; do
			[ -x "$tmp/${side}_$k" ] || continue
			"$tmp/${side}_$k" >"$tmp/$side.out" 2>/dev/null
			if ! cmp -s "$here/expected/$k.small" "$tmp/$side.out"; then
				echo "FAIL kernels: $k ($side) at 1 MB differs from expected/$k.small"
				diff -u "$here/expected/$k.small" "$tmp/$side.out" | sed '1,2d; s/^/  /'
				fail=$((fail + 1))
			fi
		done
	done
	sides="Mote"
	[ "$have_cc" -eq 1 ] && sides="Mote and C"
	echo "kernels: $n kernels at 1 MB on $host ($sides), $fail differ"
	[ "$fail" -eq 0 ]
	exit $?
fi

if [ "$mode" != compare ]; then
	echo "usage: sh bench/kernels/run.sh MOTE ROOT [check|compare]" >&2
	exit 2
fi
if [ "$have_cc" -eq 0 ]; then
	echo "kernels: compare skipped: no C compiler ($cc)"
	exit 0
fi
runs=${RUNS:-7}

# best NAME: Mote's and C's least `ns` of RUNS runs each after a warm-up of
# each, the two alternating so that both see the machine as it is
# (outputs in $tmp/m.out and $tmp/c.out)
best() {
	bm=
	bc=
	i=0
	while [ "$i" -le "$runs" ]; do
		for side in m c; do
			"$tmp/${side}_$1" >"$tmp/$side.out" 2>"$tmp/$side.err" || return 1
			ns=$(sed -n 's/^ns //p' "$tmp/$side.err")
			[ -n "$ns" ] || return 1
			[ "$i" -gt 0 ] || continue
			if [ "$side" = m ]; then
				{ [ -z "$bm" ] || [ "$ns" -lt "$bm" ]; } && bm=$ns
			else
				{ [ -z "$bc" ] || [ "$ns" -lt "$bc" ]; } && bc=$ns
			fi
		done
		i=$((i + 1))
	done
	echo "$bm $bc"
}

ccv=$("$cc" --version | head -1)
machine=$(uname -sm)
if [ "$(uname -s)" = Darwin ]; then
	machine="$(sysctl -n hw.model 2>/dev/null), $(sysctl -n machdep.cpu.brand_string 2>/dev/null), macOS $(sw_vers -productVersion 2>/dev/null)"
fi
when=$(date '+%Y-%m-%d %H:%M')
load=$(uptime | sed 's/.*load average[s]*: *//')
echo "kernels: $host; $machine; $ccv; best of $runs runs; $when; load $load"
rows=$tmp/rows
: >"$rows"
printf '%-9s %-22s %10s %10s %7s  %s\n' kernel size "Mote ms" "C ms" ratio gate
for k in $kernels; do
	mb=$(sed -n 's|^const MB: u32 = \([0-9]*\) // BENCH_MB$|\1|p' "$here/$k.mt")
	reps=$(sed -n 's|^const REPS: u32 = \([0-9]*\) // BENCH_REPS$|\1|p' "$here/$k.mt")
	build "$k" "$mb" "$reps" || { fail=$((fail + 1)); continue; }
	t=$(best "$k") || { echo "FAIL kernels: $k: a run failed"; fail=$((fail + 1)); continue; }
	mt=${t% *}
	ct=${t#* }
	if ! cmp -s "$tmp/m.out" "$tmp/c.out"; then
		echo "FAIL kernels: $k: the outputs differ"
		diff -u "$tmp/c.out" "$tmp/m.out" | sed '1,2d; s/^/  /'
		fail=$((fail + 1))
		continue
	fi
	line=$(awk -v m="$mt" -v c="$ct" -v g="$gate" -v k="$k" -v mb="$mb" -v r="$reps" 'BEGIN {
		ratio = m / c
		printf "%s|%d MB x %d|%.1f|%.1f|%.2f|%s\n", k, mb, r, m / 1e6, c / 1e6, ratio, (ratio <= g ? "PASS" : "MISS")
	}')
	echo "$line" >>"$rows"
	echo "$line" | awk -F'|' '{ printf "%-9s %-22s %10s %10s %7s  %s\n", $1, $2, $3, $4, $5, $6 }'
done
[ "$fail" -eq 0 ] || exit 1

if [ "${UPDATE:-0}" = 1 ]; then
	res=$here/results.md
	{
		echo "<!-- run.sh: from here to the end mark, written by UPDATE=1 sh bench/kernels/run.sh MOTE ROOT compare -->"
		echo "| | |"
		echo "|---|---|"
		echo "| when | $when |"
		echo "| machine | $machine |"
		echo "| host | $host, \`mote build --host $host\`, \`bench/kernels/mote.toml\` (\`opt = \"speed\"\`) |"
		echo "| C compiler | $ccv, \`-std=c11 -O2\` |"
		echo "| timing | the kernel's passes only, by the program's own monotonic clock; best of $runs runs after a warm-up, the two sides alternating; the load average when it started: $load |"
		echo
		echo "| kernel | size | Mote ms | C ms | ratio | gate (≤ $gate) |"
		echo "|---|---|---:|---:|---:|---|"
		awk -F'|' '{ printf "| %s | %s | %s | %s | %s | %s |\n", $1, $2, $3, $4, $5, $6 }' "$rows"
		echo "<!-- run.sh: end -->"
	} >"$tmp/table"
	if grep -q '^<!-- run.sh: from here' "$res" 2>/dev/null; then
		awk -v t="$tmp/table" '
			/^<!-- run.sh: from here/ { while ((getline l < t) > 0) print l; skip = 1; next }
			/^<!-- run.sh: end -->/ { skip = 0; next }
			!skip { print }' "$res" >"$tmp/res" && cp "$tmp/res" "$res"
	else
		cp "$tmp/table" "$res"
	fi
	echo "kernels: wrote $res"
fi
exit 0
