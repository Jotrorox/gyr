#!/bin/sh
# Check the portable CLI and validation even without hardware. The caller
# may additionally pass an engine after it has verified a working device.
set -u
gyr=${1:?usage: diagnostics.sh GYR ROOT [ENGINE]}
root=${2:?usage: diagnostics.sh GYR ROOT [ENGINE]}
engine=${3:-cpu_lanes}
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-diagnostics.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

fail() {
	echo "FAIL  gpu diagnostics ($engine): $1" >&2
	cat "$tmp/out" "$tmp/err" >&2
	exit 1
}

run_gyr() {
	bounded 120 "$gyr" "$@" >"$tmp/out" 2>"$tmp/err"
}

if [ "$engine" = cpu_lanes ]; then
	# A program importing gpu without any shader blocks must still diagnose
	# a misspelled engine before attempting to link and run a native image.
	if run_gyr gpu info --shader-engine bogus; then fail "accepted an unknown engine"; fi
	grep -q -- '--shader-engine bogus: host .* offers' "$tmp/err" || fail "missing engine diagnostic"
	if run_gyr gpu stat; then fail "accepted an unknown command"; fi
	grep -q 'gyr gpu info' "$tmp/err" || fail "missing usage"
	if run_gyr gpu inspect || run_gyr gpu inspect trace --headless; then fail "accepted incomplete inspector arguments"; fi
	grep -q 'gyr gpu inspect TRACE' "$tmp/err" || fail "missing inspector usage"
fi

run_gyr gpu info --shader-engine "$engine" || fail "cannot query capabilities"
grep -q "^backend: .*($engine" "$tmp/out" || fail "wrong backend"
grep -q '^device: .' "$tmp/out" || fail "missing device name"
grep -q '^texture formats:.* U8x4' "$tmp/out" || fail "missing texture format"
if [ "$engine" = spirv ]; then
	grep -Eq '^type: (integrated|discrete|virtual|cpu|other) Vulkan: [1-9][0-9]*\.[0-9]+\.[0-9]+ driver id: [0-9]+' "$tmp/out" || fail "missing adapter class, API or driver id"
fi
if [ "$engine" != cpu_lanes ]; then
	grep -q '^sample counts: 1' "$tmp/out" || fail "missing sample counts"
fi
probe=$root/test/gpu/diagnostics.gyr
run_gyr run --shader-engine "$engine" "$probe" || fail "release run"
if grep -q '^gyr: gpu-debug:' "$tmp/err"; then fail "debug checks in a normal build"; fi
run_gyr run --gpu-debug --shader-engine "$engine" "$probe" || fail "debug run"
grep -q '^gyr: gpu-debug: pass twice: a texture can occupy only one color slot' "$tmp/err" || fail "named pass diagnostic"
for op in msaa target target_depth; do
	grep -q "^gyr: gpu-debug: $op:" "$tmp/err" || fail "$op diagnostic"
done
if [ "$engine" != cpu_lanes ]; then
	grep -q '^gyr: gpu-debug: target_add:' "$tmp/err" || fail "duplicate attachment"
	if run_gyr run --gpu-debug --shader-engine "$engine" "$root/test/gpu/bad_index.gyr"; then
		fail "out-of-bounds indexed draw accepted"
	fi
	grep -q '^gyr: gpu-debug: draw_indexed: first + count' "$tmp/err" || fail "index range diagnostic"
fi
if run_gyr run --gpu-debug --shader-engine "$engine" "$probe" -- short; then
	fail "short upload accepted"
fi
grep -q '^gyr: gpu-debug: fill: expected exactly' "$tmp/err" || fail "missing upload diagnostic"
echo "ok    gpu diagnostics ($engine)"
