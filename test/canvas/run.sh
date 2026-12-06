#!/bin/sh
# lib/canvas at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples   lib/canvas/examples/{plasma,compute,feedback}, type-checked
#                  on every machine (their window needs a Mac's window
#                  server, which CI has not);
#   test/canvas/check  a headless canvas off the screen: a frame, its
#                  uniforms reaching a shader, the built-in fullscreen
#                  triangle's blit (texel for texel and filtered), held to
#                  expected/check.txt on msl (a Mac with a Metal device) and
#                  spirv (the same Mac with Homebrew's Vulkan loader and
#                  MoltenVK; GYR_GPU_SPIRV=0 skips it). No window opens.
#
# usage: sh test/canvas/run.sh GYR ROOT    (UPDATE=1 rewrites check.txt from
# msl)
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/canvas
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-canvas.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

# the examples, type-checked on every machine
for ex in plasma compute feedback; do
	ran=$((ran + 1))
	if (cd "$root/lib/canvas/examples/$ex" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    canvas $ex: lib/canvas/examples/$ex checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		echo "FAIL  canvas $ex: lib/canvas/examples/$ex does not check"
		fail=$((fail + 1))
	fi
done

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
esac
if [ "$native" != macos-aarch64 ]; then
	echo "skip  canvas check: $(uname -s) $(uname -m) has no GPU engine here"
	echo "canvas: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# the headless check, on every engine the Mac has
check() {
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ] && [ "$2" = msl ]; then
		cp "$tmp/check-$2.out" "$here/expected/check.txt"
		echo "UPDATED test/canvas/expected/check.txt (msl)"
	elif cmp -s "$here/expected/check.txt" "$tmp/check-$2.out"; then
		echo "ok    canvas check ($2): every line as test/canvas/expected/check.txt"
	else
		echo "FAIL  canvas check ($2) against test/canvas/expected/check.txt:"
		diff "$here/expected/check.txt" "$tmp/check-$2.out" | sed 's/^/  /'
		fail=$((fail + 1))
	fi
}

run() {
	eng=$1
	if ! bounded 300 "$gyr" build --host macos-aarch64 --shader-engine "$eng" "$here/check" -o "$tmp/check-$eng" >"$tmp/check-$eng.build" 2>&1; then
		cat "$tmp/check-$eng.build"
		echo "FAIL  canvas check: test/canvas/check does not build on $eng"
		fail=$((fail + 1))
		return 1
	fi
	bounded 120 "$tmp/check-$eng" >"$tmp/check-$eng.out" 2>"$tmp/check-$eng.err"
	st=$?
	if [ "$st" != 0 ]; then
		cat "$tmp/check-$eng.err"
		echo "FAIL  canvas check ($eng): exit $st"
		fail=$((fail + 1))
		return 1
	fi
	return 0
}

if run msl && [ -s "$tmp/check-msl.out" ]; then
	check 1 msl
elif grep -q 'no device' "$tmp/check-msl.err" 2>/dev/null; then
	echo "skip  canvas check (msl): this Mac has no Metal device"
else
	echo "FAIL  canvas check (msl): nothing printed"
	fail=$((fail + 1))
fi

if [ "${GYR_GPU_SPIRV:-1}" = 0 ]; then
	echo "skip  canvas check (spirv): GYR_GPU_SPIRV=0"
elif [ ! -f /opt/homebrew/lib/libvulkan.1.dylib ] || [ ! -f /opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json ]; then
	echo "skip  canvas check (spirv): no Vulkan loader and MoltenVK in /opt/homebrew"
elif run spirv; then
	check 0 spirv
fi

echo "canvas: $ran runs, $fail failed"
[ "$fail" = 0 ]
