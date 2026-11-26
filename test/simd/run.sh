#!/bin/sh
# std.simd and #[dispatch] natively and on x86-64 (docs/simd.md §11):
#
#   1. test/simd/lanes.mt under mote test on the AArch64 host that runs
#      here (NEON), every test passing; the same file is the RP2350's
#      golden (the scalar fallback);
#   2. test/simd/kernel.mt, the line counter's kernel against a plain loop
#      at every length and offset, run natively: status 0;
#   3. bench/simd/count_lines.mt built for linux-x86_64: at most 4096 bytes
#      (the concept's gate) with three dispatch bodies, whose listing shows
#      AVX2 (vpcmpeqb ymm), SSE (pcmpeqb xmm) and the cpuid of __mote_cpu;
#      for linux-aarch64 and macos-aarch64: two bodies (dotprod, neon) and
#      udot in the listing;
#   4. with MOTE_CONTAINER_AMD64 set (a command with {dir} and {name}, as
#      MOTE_CONTAINER, that runs an x86-64 Linux image), test/simd/
#      x86_smoke.mt three times, each of AVX2, SSE4.2 and SSE2 first:
#      status 0 each. Without it, a line says so.
#
# Steps 1 and 2 are skipped, with a line, on a machine that is no AArch64
# host.
#
# usage: test/simd/run.sh MOTE ROOT

set -u
mote=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-simd.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() {
	echo "simd: $*"
	fail=1
}

case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
*) native= ;;
esac

# 1, 2
if [ -n "$native" ]; then
	if ! bounded 300 "$mote" test "$root/test/simd/lanes.mt" --host "$native" >"$tmp/lanes.out" 2>&1; then
		cat "$tmp/lanes.out"
		bad "lanes.mt failed natively on $native"
	elif ! grep -q '^result    7 passed, 0 failed' "$tmp/lanes.out"; then
		cat "$tmp/lanes.out"
		bad "lanes.mt: not every test passed on $native"
	fi
	st=0
	bounded 300 "$mote" run --host "$native" "$root/test/simd/kernel.mt" >"$tmp/kernel.out" 2>&1 || st=$?
	[ "$st" = 0 ] || { cat "$tmp/kernel.out"; bad "kernel.mt gave status $st on $native"; }
else
	echo "simd: no AArch64 host here, lanes.mt and kernel.mt not run natively"
fi

# 3
cl=$root/bench/simd/count_lines.mt
"$mote" build --host linux-x86_64 "$cl" -o "$tmp/cl_x64" >"$tmp/b.out" 2>&1 || bad "count_lines.mt did not build for linux-x86_64: $(cat "$tmp/b.out")"
if [ -f "$tmp/cl_x64" ]; then
	sz=$(wc -c <"$tmp/cl_x64" | tr -d ' ')
	[ "$sz" -le 4096 ] || bad "the x86-64 line counter is $sz bytes, over the gate's 4096"
	"$mote" build --host linux-x86_64 --asm "$cl" >"$tmp/x64.asm" 2>&1
	for want in 'count_newlines\[avx2\]' 'count_newlines\[sse42\]' 'count_newlines\[sse2\]' \
		'vpcmpeqb ymm' 'pcmpeqb xmm' 'vpsadbw ymm' 'psadbw xmm' 'cpuid' 'call r11'; do
		grep -q "$want" "$tmp/x64.asm" || bad "the x86-64 line counter's listing has no '$want'"
	done
	n=$(grep -c '^[0-9a-f]* <count_newlines\[' "$tmp/x64.asm")
	[ "$n" = 3 ] || bad "the x86-64 line counter has $n dispatch bodies, not 3"
fi
for h in linux-aarch64 macos-aarch64; do
	"$mote" build --host "$h" --asm "$cl" >"$tmp/$h.asm" 2>&1 || { bad "count_lines.mt did not build for $h"; continue; }
	n=$(grep -c '^[0-9a-f]* <count_newlines\[' "$tmp/$h.asm")
	[ "$n" = 2 ] || bad "the $h line counter has $n dispatch bodies, not 2"
	grep -q 'udot' "$tmp/$h.asm" || bad "the $h line counter's listing has no udot"
	grep -q 'cmeq' "$tmp/$h.asm" || bad "the $h line counter's listing has no cmeq"
done

# 4
if [ -n "${MOTE_CONTAINER_AMD64:-}" ]; then
	k=0
	for first in "avx2, sse42, sse2" "sse42, sse2" "sse2"; do
		k=$((k + 1))   # a new name each: a container's view of the directory may lag
		sed "s/#\[dispatch(avx2, sse42, sse2, neon)\]/#[dispatch($first)]/" \
			"$root/test/simd/x86_smoke.mt" >"$tmp/smoke$k.mt"
		"$mote" build --host linux-x86_64 "$tmp/smoke$k.mt" -o "$tmp/smoke$k" >/dev/null 2>&1 ||
			{ bad "x86_smoke.mt ($first) did not build"; continue; }
		cmd=$(printf '%s' "$MOTE_CONTAINER_AMD64" | sed "s|{dir}|$tmp|g; s|{name}|smoke$k|g")
		st=0
		bounded 300 sh -c "$cmd" >"$tmp/smoke.out" 2>&1 || st=$?
		[ "$st" = 0 ] || bad "x86_smoke.mt with $first first gave status $st: $(head -3 "$tmp/smoke.out")"
	done
else
	echo "simd: MOTE_CONTAINER_AMD64 not set, the x86-64 bodies not run"
fi

exit $fail
