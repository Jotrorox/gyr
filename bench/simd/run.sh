#!/bin/sh
# The SIMD line counter against hand-written intrinsics C (docs/simd.md
# §11, Phase 4 task 77's Done line): bench/simd/count_lines.mt and
# bench/simd/count_lines.c (NEON intrinsics on AArch64, AVX2 on x86-64,
# built with this machine's clang -O2) count the newlines of a 1 GiB file;
# both answers are checked against wc -l, each program's best wall-clock
# time (bench/simd/wall.c) over interleaved rounds is taken, and the ratio
# printed.
# The images' sizes are printed too: the x86-64 static ELF (three dispatch
# bodies, the concept's <= 4 KB), the AArch64 ELF and Mach-O (two).
#
# usage: bench/simd/run.sh MOTE ROOT [x86]
#   the host that runs here is used: macos-aarch64 or linux-aarch64, or
#   with "x86" linux-x86_64 natively (an x86-64 runner; no time taken
#   under emulation means anything, so nothing else runs it).
# env: ROUNDS (default 12), SIZE (bytes, default 1073741824), CLANG (clang),
#      UPDATE=1 rewrites bench/simd/results.md with the numbers.

set -u
mote=$1
root=$2
arch=${3:-}
rounds=${ROUNDS:-12}
size=${SIZE:-1073741824}
clang=${CLANG:-clang}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-simdbench.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case "$arch:$(uname -s) $(uname -m)" in
":Darwin arm64") host=macos-aarch64 ;;
":Linux aarch64") host=linux-aarch64 ;;
"x86:Linux x86_64") host=linux-x86_64 ;;
*)
	echo "simd bench: skipped (no native host for this machine; x86-64: run with 'x86' on Linux x86-64)"
	exit 0
	;;
esac
if ! command -v "$clang" >/dev/null 2>&1; then
	echo "simd bench: skipped (no $clang)"
	exit 0
fi

cflags="-O2"
[ "$host" = linux-x86_64 ] && cflags="-O2 -mavx2"
"$clang" $cflags -o "$tmp/count_c" "$root/bench/simd/count_lines.c" || exit 1
"$clang" -O2 -o "$tmp/wall" "$root/bench/simd/wall.c" || exit 1
"$mote" build --host "$host" "$root/bench/simd/count_lines.mt" -o "$tmp/count_mote" >/dev/null || exit 1

# the file: lines of 75 bytes, a tab and a carriage return now and then
yes 'the quick brown fox jumps over the lazy dog, and then it naps for a while' |
	head -c "$size" >"$tmp/big.txt"
want=$(wc -l <"$tmp/big.txt" | tr -d ' ')
got_c=$("$tmp/count_c" <"$tmp/big.txt")
got_m=$("$tmp/count_mote" <"$tmp/big.txt")
[ "$got_c" = "$want" ] || { echo "simd bench: the C version counted $got_c, wc -l $want"; exit 1; }
[ "$got_m" = "$want" ] || { echo "simd bench: the Mote version counted $got_m, wc -l $want"; exit 1; }

# ROUNDS rounds, each the best of 5 runs of C and then of Mote, so that a
# burst of other work on the machine falls on both; the best of all rounds
# and the median round are compared.
: >"$tmp/rounds"
r=0
while [ "$r" -lt "$rounds" ]; do
	echo "C $("$tmp/wall" 5 "$tmp/big.txt" "$tmp/count_c")" >>"$tmp/rounds"
	echo "M $("$tmp/wall" 5 "$tmp/big.txt" "$tmp/count_mote")" >>"$tmp/rounds"
	r=$((r + 1))
done
pick() {   # pick C|M min|median: "wall user sys" of that round
	grep "^$1 " "$tmp/rounds" | sort -k2n | awk -v w="$2" '{ l[NR] = $2 " " $3 " " $4 }
		END { print (w == "min") ? l[1] : l[int((NR + 1) / 2)] }'
}
set -- $(pick C min)
c_t=$1 c_u=$2 c_s=$3
set -- $(pick M min)
m_t=$1 m_u=$2 m_s=$3
c_med=$(pick C median | cut -d' ' -f1)
m_med=$(pick M median | cut -d' ' -f1)
ratio=$(awk -v m="$m_t" -v c="$c_t" 'BEGIN { printf "%.3f", m / c }')
ratio_med=$(awk -v m="$m_med" -v c="$c_med" 'BEGIN { printf "%.3f", m / c }')
verdict=$(awk -v r="$ratio" 'BEGIN { print (r <= 1.10) ? "PASS" : "MISS" }')

size_of() {
	"$mote" build --host "$1" "$root/bench/simd/count_lines.mt" -o "$tmp/sz" >/dev/null 2>&1 &&
		wc -c <"$tmp/sz" | tr -d ' '
}
s_x64=$(size_of linux-x86_64)
s_l64=$(size_of linux-aarch64)
s_mac=$(size_of macos-aarch64)

machine=$(sysctl -n machdep.cpu.brand_string 2>/dev/null || grep -m1 'model name' /proc/cpuinfo 2>/dev/null | sed 's/.*: //' || uname -m)
cv=$("$clang" --version | head -1)
printf 'host %s, %s, %s\n' "$host" "$machine" "$cv"
printf 'file: %s bytes, %s lines\n' "$size" "$want"
printf 'C (intrinsics, clang %s): %ss (user %s, sys %s)\n' "$cflags" "$c_t" "$c_u" "$c_s"
printf 'Mote:                      %ss (user %s, sys %s)\n' "$m_t" "$m_u" "$m_s"
printf 'Mote / C: %s best, %s median round  (gate 1.10 on the best: %s)\n' "$ratio" "$ratio_med" "$verdict"
printf 'sizes: linux-x86_64 %s bytes (3 bodies; gate 4096), linux-aarch64 %s, macos-aarch64 %s\n' \
	"$s_x64" "$s_l64" "$s_mac"

if [ "${UPDATE:-0}" = 1 ]; then
	out=$root/bench/simd/results.md
	{
		echo "# The SIMD line counter (Phase 4 task 77, docs/simd.md §11)"
		echo
		echo "Measured by \`UPDATE=1 sh bench/simd/run.sh MOTE . $arch\` on $(date -u +%Y-%m-%d):"
		echo "$host, $machine; $cv. The newlines of a $size-byte file"
		echo "(lines of 75 bytes) read from stdin a mebibyte at a time, the file in the"
		echo "page cache; $rounds interleaved rounds, each the best of 5 runs of C and then"
		echo "of Mote (bench/simd/wall.c): the best round of each below."
		echo
		echo "| program | wall (s) | user (s) | sys (s) |"
		echo "|---|---|---|---|"
		echo "| C, NEON/AVX2 intrinsics, clang $cflags (bench/simd/count_lines.c) | $c_t | $c_u | $c_s |"
		echo "| Mote, #[dispatch] over simd<u8, 64> (bench/simd/count_lines.mt) | $m_t | $m_u | $m_s |"
		echo
		echo "Mote / C = **$ratio** (the median rounds: $c_med s and $m_med s, $ratio_med):"
		echo "the gate is 1.10 on the best, **$verdict**."
		echo
		echo "| image | bytes |"
		echo "|---|---|"
		echo "| linux-x86_64 static ELF, three bodies (avx2, sse42, sse2) | $s_x64 (gate: 4096) |"
		echo "| linux-aarch64 static ELF, two bodies (dotprod, neon) | $s_l64 |"
		echo "| macos-aarch64 Mach-O, two bodies | $s_mac |"
	} >"$out.tmp"
	if [ -f "$root/bench/simd/notes.md" ]; then
		{ echo; cat "$root/bench/simd/notes.md"; } >>"$out.tmp"
	fi
	mv "$out.tmp" "$out"
	echo "simd bench: wrote $out"
fi
