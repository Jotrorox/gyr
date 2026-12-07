#!/bin/sh
# lib/gui at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples    lib/gui/examples/widgets (event-driven),
#                   lib/gui/examples/hud (a debug panel inside lib/game's
#                   loop), lib/gui/examples/studio (full desktop app
#                   showcase) and lib/gui/examples/windows (two windows of
#                   one application), type-checked on every machine (and
#                   studio and windows built/linked on macOS to catch
#                   framework/symbol/events regressions; their windows need
#                   a Mac's window server, which CI has not);
#                   (the editor itself is driven against a document in
#                   lib/gui/tests, with no window and no GPU);
#   test/gui/check  a frame of the starter widgets drawn by a renderer
#                   with no window into a texture: its boxes, their
#                   rectangles and the pixels read back held to
#                   expected/check.txt on msl (a Mac with a Metal device)
#                   and spirv (the same Mac with Homebrew's Vulkan loader
#                   and MoltenVK; GYR_GPU_SPIRV=0 skips it). No window
#                   opens.
#
# usage: sh test/gui/run.sh GYR ROOT    (UPDATE=1 rewrites check.txt from
# msl)
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/gui
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-gui.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

# the examples, type-checked on every machine
for ex in widgets hud studio windows; do
	ran=$((ran + 1))
	if (cd "$root/lib/gui/examples/$ex" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    gui $ex: lib/gui/examples/$ex checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		echo "FAIL  gui $ex: lib/gui/examples/$ex does not check"
		fail=$((fail + 1))
	fi
done

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
esac
if [ "$native" != macos-aarch64 ]; then
	echo "skip  gui check: $(uname -s) $(uname -m) has no GPU engine here"
	echo "gui: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# build and link the full studio and windows demos into $tmp to catch regressions
for ex in studio windows; do
	ran=$((ran + 1))
	if bounded 300 "$gyr" build --host macos-aarch64 "$root/lib/gui/examples/$ex" -o "$tmp/$ex" >"$tmp/$ex.build" 2>&1; then
		echo "ok    gui $ex: lib/gui/examples/$ex builds and links"
	else
		sed 's/^/  /' "$tmp/$ex.build"
		echo "FAIL  gui $ex: lib/gui/examples/$ex does not build"
		fail=$((fail + 1))
	fi
done

# the headless check, on every engine the Mac has
check() {
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ] && [ "$2" = msl ]; then
		cp "$tmp/check-$2.out" "$here/expected/check.txt"
		echo "UPDATED test/gui/expected/check.txt (msl)"
	elif cmp -s "$here/expected/check.txt" "$tmp/check-$2.out"; then
		echo "ok    gui check ($2): every line as test/gui/expected/check.txt"
	else
		echo "FAIL  gui check ($2) against test/gui/expected/check.txt:"
		diff "$here/expected/check.txt" "$tmp/check-$2.out" | sed 's/^/  /'
		fail=$((fail + 1))
	fi
}

run() {
	eng=$1
	if ! bounded 300 "$gyr" build --host macos-aarch64 --shader-engine "$eng" "$here/check" -o "$tmp/check-$eng" >"$tmp/check-$eng.build" 2>&1; then
		cat "$tmp/check-$eng.build"
		echo "FAIL  gui check: test/gui/check does not build on $eng"
		fail=$((fail + 1))
		return 1
	fi
	bounded 120 "$tmp/check-$eng" >"$tmp/check-$eng.out" 2>"$tmp/check-$eng.err"
	st=$?
	if [ "$st" != 0 ]; then
		cat "$tmp/check-$eng.err"
		echo "FAIL  gui check ($eng): exit $st"
		fail=$((fail + 1))
		return 1
	fi
	return 0
}

if run msl && [ -s "$tmp/check-msl.out" ]; then
	check 1 msl
elif grep -q 'no device' "$tmp/check-msl.err" 2>/dev/null; then
	echo "skip  gui check (msl): this Mac has no Metal device"
else
	echo "FAIL  gui check (msl): nothing printed"
	fail=$((fail + 1))
fi

if [ "${GYR_GPU_SPIRV:-1}" = 0 ]; then
	echo "skip  gui check (spirv): GYR_GPU_SPIRV=0"
elif [ ! -f /opt/homebrew/lib/libvulkan.1.dylib ] || [ ! -f /opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json ]; then
	echo "skip  gui check (spirv): no Vulkan loader and MoltenVK in /opt/homebrew"
elif run spirv; then
	check 0 spirv
fi

echo "gui: $ran runs, $fail failed"
[ "$fail" = 0 ]
