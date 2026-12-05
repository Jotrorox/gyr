#!/bin/sh
# lib/gfx at run time (golden cases cannot skip by platform, so this is a
# script step; both programs are golden `gyr check` cases as well), and
# its example, lib/gfx/examples/view, type-checked:
#
#   test/gfx/dump    glyph coverage as text, run natively on any host that
#                    runs programs here (macos-aarch64, linux-aarch64,
#                    linux-x86_64), its output, in the golden runner's
#                    format, against dump/src/main.native.expected: the
#                    rasteriser is f32 without fused multiply-adds, so
#                    every host prints the same bytes;
#   test/gfx/render  the renderer through std.gpu's frame capture: a known
#                    scene into a CAMetalLayer in no window, captured and
#                    held to render/reference.ppm, each channel within 2,
#                    on msl (a Mac with a Metal device) and spirv (the same
#                    Mac with Homebrew's Vulkan loader and MoltenVK;
#                    GYR_GPU_SPIRV=0 skips it). No window opens.
#
# usage: sh test/gfx/run.sh GYR ROOT    (UPDATE=1 rewrites the dump's
# golden and, from msl, the reference image)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/gfx
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-gfx.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

# the example, type-checked on every machine (golden cases are test/'s)
ran=$((ran + 1))
if (cd "$root/lib/gfx/examples/view" && "$gyr" check) >"$tmp/view.check" 2>&1; then
	echo "ok    gfx view: lib/gfx/examples/view checks"
else
	sed 's/^/  /' "$tmp/view.check"
	echo "FAIL  gfx view: lib/gfx/examples/view does not check"
	fail=$((fail + 1))
fi

if [ -z "$native" ]; then
	echo "skip  gfx dump and render: $(uname -s) $(uname -m) runs no programs here"
	echo "gfx: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# the dump, natively
ran=$((ran + 1))
if ! bounded 300 "$gyr" build --host "$native" "$here/dump" -o "$tmp/dump" >"$tmp/dump.build" 2>&1; then
	cat "$tmp/dump.build"
	echo "FAIL  gfx dump: test/gfx/dump does not build for $native"
	fail=$((fail + 1))
else
	bounded 60 "$tmp/dump" </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	want=$here/dump/src/main.native.expected
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$want" ] || ! cmp -s "$want" "$tmp/actual"; then
			cp "$tmp/actual" "$want"
			echo "UPDATED test/gfx/dump/src/main.native.expected"
		fi
	elif diff -u "$want" "$tmp/actual" >"$tmp/diff"; then
		echo "ok    gfx dump ($native): glyph coverage as test/gfx/dump/src/main.native.expected"
	else
		echo "FAIL  gfx dump ($native) differs from test/gfx/dump/src/main.native.expected:"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
fi

if [ "$native" != macos-aarch64 ]; then
	echo "skip  gfx render: not a Mac (Linux CI has no GPU)"
	echo "gfx: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# render ENGINE UPDATE: built, run against the reference (or writing it)
render() {
	eng=$1 up=$2
	ran=$((ran + 1))
	if ! bounded 300 "$gyr" build --host macos-aarch64 --shader-engine "$eng" "$here/render" -o "$tmp/render-$eng" >"$tmp/render-$eng.build" 2>&1; then
		cat "$tmp/render-$eng.build"
		echo "FAIL  gfx render ($eng): test/gfx/render does not build"
		fail=$((fail + 1))
		return
	fi
	mode=
	[ "${UPDATE:-0}" = 1 ] && [ "$up" = 1 ] && mode=update
	# shellcheck disable=SC2086
	bounded 120 "$tmp/render-$eng" "$here/render/reference.ppm" $mode >"$tmp/render-$eng.out" 2>&1
	st=$?
	if [ "$st" = 2 ] && grep -q 'no device' "$tmp/render-$eng.out"; then
		echo "skip  gfx render ($eng): no device"
		ran=$((ran - 1))
	elif [ "$st" != 0 ]; then
		sed 's/^/  /' "$tmp/render-$eng.out"
		echo "FAIL  gfx render ($eng): exit $st"
		fail=$((fail + 1))
	elif [ -n "$mode" ]; then
		echo "UPDATED test/gfx/render/reference.ppm ($eng)"
	else
		echo "ok    gfx render ($eng): $(grep '^exact render.frame' "$tmp/render-$eng.out" | sed 's/^exact render.frame //'); every channel within 2 of test/gfx/render/reference.ppm"
	fi
}

render msl 1
if [ "${GYR_GPU_SPIRV:-1}" = 0 ]; then
	echo "skip  gfx render (spirv): GYR_GPU_SPIRV=0"
elif [ ! -f /opt/homebrew/lib/libvulkan.1.dylib ] || [ ! -f /opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json ]; then
	echo "skip  gfx render (spirv): no Vulkan loader and MoltenVK in /opt/homebrew"
else
	render spirv 0
fi

echo "gfx: $ran runs, $fail failed"
[ "$fail" = 0 ]
