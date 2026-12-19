#!/bin/sh
# The GPU pipeline on every engine, off the screen (docs/gpu.md §10.9):
#
#   test/gpu/lanes  every part of Lane Gyr (docs/shader.md §7), built with
#                   --shader-engine cpu_lanes, msl and spirv, its lines held
#                   by test/gpu/compare.awk to test/gpu/expected/lanes.txt,
#                   the CPU-lanes engine's: bit for bit, within the ulps or
#                   the error a line names, or flushed subnormals (ftz);
#   test/gpu/draw   vertex and fragment stages into textures (gpu.target)
#                   read back: every topology, blending, depth, varyings,
#                   the pixel input, sampling, storage textures, two targets
#                   in a frame and a submit(), on msl and spirv, against
#                   expected/draw.txt; and `draw nowhere`, a draw with no
#                   target and no window, which must end the program
#                   naming the backend;
#   test/gpu/layer  the window path with no window: a CAMetalLayer in no
#                   window (msl), a headless surface (spirv): capture,
#                   present, an empty frame, a resize (msl), against
#                   expected/layer.txt and layer-spirv.txt.
#
# Where each runs: cpu_lanes natively, on linux-aarch64 in GYR_CONTAINER and
# on linux-x86_64 in GYR_CONTAINER_AMD64 (`--wake epoll`: QEMU has no
# io_uring), each skipped with a line where it cannot; msl on a Mac with a
# Metal device; spirv on a Mac where Homebrew's Vulkan loader and MoltenVK
# are (GYR_GPU_SPIRV=0 skips it), or native Linux/Windows Vulkan with
# GYR_GPU_SPIRV=1 (the desktop workflow). No window opens.
#
# usage: sh test/gpu/run.sh GYR ROOT    (UPDATE=1 rewrites the goldens:
# lanes.txt from cpu_lanes, draw.txt and layer.txt from msl, layer-spirv.txt
# from spirv)
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/gpu
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-gpu.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
MINGW*|MSYS*|CYGWIN*) native=windows-x86_64 ;;
esac

# check NAME GOLDEN ENGINE: $tmp/NAME.out against expected/GOLDEN
check() {
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ] && [ "$4" = 1 ]; then
		cp "$tmp/$1.out" "$here/expected/$2"
		echo "UPDATED test/gpu/expected/$2 ($3)"
	elif awk -f "$here/compare.awk" "$here/expected/$2" "$tmp/$1.out" >"$tmp/$1.diff"; then
		echo "ok    gpu $1 ($3): every line as test/gpu/expected/$2"
	else
		echo "FAIL  gpu $1 ($3) against test/gpu/expected/$2:"
		sed 's/^/  /' "$tmp/$1.diff"
		fail=$((fail + 1))
	fi
}

# run NAME PROJECT HOST ENGINE [ARGS…]: built and run, stdout in $tmp/NAME.out
run() {
	name=$1 proj=$2 h=$3 eng=$4
	shift 4
	wake=
	[ "$h" = linux-x86_64 ] && wake="--wake epoll"
	if [ "$h" = "$native" ]; then
		exe=$tmp/$name
		[ "$h" = windows-x86_64 ] && exe=$exe.exe
		# shellcheck disable=SC2086
		if ! bounded 300 "$gyr" build --host "$h" $wake --shader-engine "$eng" "$here/$proj" -o "$exe" >"$tmp/$name.build" 2>&1; then
			cat "$tmp/$name.build"
			echo "FAIL  gpu $name: test/gpu/$proj does not build for $h on $eng"
			fail=$((fail + 1))
			return 1
		fi
		if [ "$eng" = msl ] && otool -L "$exe" | grep -q libvulkan; then
			otool -L "$exe"
			echo "FAIL  gpu $name: msl image loads libvulkan"
			fail=$((fail + 1))
			return 1
		fi
		bounded 120 "$exe" "$@" >"$tmp/$name.out" 2>"$tmp/$name.err"
	else
		# shellcheck disable=SC2086
		bounded 600 "$gyr" run --host "$h" $wake --shader-engine "$eng" "$here/$proj" -- "$@" >"$tmp/$name.out" 2>"$tmp/$name.err"
	fi
	st=$?
	if [ "$st" != 0 ]; then
		cat "$tmp/$name.err"
		echo "FAIL  gpu $name: exit $st"
		fail=$((fail + 1))
		return 1
	fi
	# gyr run's own lines (the build's bar) are not the program's
	grep -v '^/.*: .*bytes$' "$tmp/$name.out" >"$tmp/$name.o2" || true
	mv "$tmp/$name.o2" "$tmp/$name.out"
	return 0
}

# the CPU-lanes engine, on every host that runs here
for h in macos-aarch64 linux-aarch64 linux-x86_64; do
	var=GYR_CONTAINER
	[ "$h" = linux-x86_64 ] && var=GYR_CONTAINER_AMD64
	eval "cont=\${$var:-}"
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "$cont" ]; }; then
		echo "skip  gpu lanes on $h with cpu_lanes: neither this machine nor $var"
		continue
	fi
	up=0
	[ "$h" = "$native" ] && up=1
	run "lanes-cpu-$h" lanes "$h" cpu_lanes && check "lanes-cpu-$h" lanes.txt "cpu_lanes on $h" "$up"
done

# Device-independent diagnostics and reload tests after a device probe.
extras() {
	ran=$((ran + 1))
	sh "$here/diagnostics.sh" "$gyr" "$root" "$1" || fail=$((fail + 1))
	if [ "$1" != cpu_lanes ]; then
		ran=$((ran + 1))
		sh "$here/reload.sh" "$gyr" "$root" "$native" "$1" || fail=$((fail + 1))
		ran=$((ran + 1))
		sh "$here/visual.sh" "$gyr" "$root" "$native" "$1" || fail=$((fail + 1))
	fi
}
if [ -n "$native" ]; then extras cpu_lanes; fi
if [ "$native" != macos-aarch64 ]; then
	if [ "${GYR_GPU_SPIRV:-0}" = 1 ] && [ -n "$native" ]; then
		extras spirv
		for proj in draw advanced; do
			run "$proj-spirv" "$proj" "$native" spirv && check "$proj-spirv" "$proj.txt" "spirv on $native" 0
		done
	else
		echo "skip  gpu native Vulkan (use GYR_GPU_SPIRV=1 on a Vulkan host)"
	fi
	echo "gpu: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# Metal, when the Mac has a device
if run probe-msl lanes macos-aarch64 msl; then
	check probe-msl lanes.txt "msl" 0
	extras msl
	run draw-msl draw macos-aarch64 msl && check draw-msl draw.txt "msl" 1
	run advanced-msl advanced macos-aarch64 msl && check advanced-msl advanced.txt "msl" 1
	run layer-msl layer macos-aarch64 msl && check layer-msl layer.txt "msl" 1
	# a draw with nowhere to draw ends the program, saying so
	"$gyr" build --host macos-aarch64 --shader-engine msl "$here/draw" -o "$tmp/nowhere" >/dev/null 2>&1
	bounded 60 "$tmp/nowhere" nowhere >"$tmp/nowhere.out" 2>"$tmp/nowhere.err"
	st=$?
	ran=$((ran + 1))
	if [ "$st" = 0 ] || ! grep -q '^gyr: gpu.metal: a draw with nowhere to draw' "$tmp/nowhere.err"; then
		cat "$tmp/nowhere.out" "$tmp/nowhere.err"
		echo "FAIL  gpu nowhere (msl): exit $st, without the message"
		fail=$((fail + 1))
	else
		echo "ok    gpu nowhere (msl): a draw with no target and no window ends the program (exit $st)"
	fi
elif grep -q 'no device' "$tmp/probe-msl.err" 2>/dev/null; then
	echo "skip  gpu msl: this Mac has no Metal device"
fi

# Vulkan through MoltenVK
if [ "${GYR_GPU_SPIRV:-1}" = 0 ]; then
	echo "skip  gpu spirv: GYR_GPU_SPIRV=0"
elif [ ! -f /opt/homebrew/lib/libvulkan.1.dylib ] || [ ! -f /opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json ]; then
	echo "skip  gpu spirv: no Vulkan loader and MoltenVK in /opt/homebrew"
else
	extras spirv
	run lanes-spirv lanes macos-aarch64 spirv && check lanes-spirv lanes.txt "spirv on MoltenVK" 0
	run draw-spirv draw macos-aarch64 spirv && check draw-spirv draw.txt "spirv on MoltenVK" 0
	run advanced-spirv advanced macos-aarch64 spirv && check advanced-spirv advanced.txt "spirv on MoltenVK" 0
	run layer-spirv layer macos-aarch64 spirv && check layer-spirv layer-spirv.txt "spirv on MoltenVK" 1
	"$gyr" build --host macos-aarch64 --shader-engine spirv "$here/draw" -o "$tmp/nowhere-v" >/dev/null 2>&1
	bounded 60 "$tmp/nowhere-v" nowhere >"$tmp/nowhere-v.out" 2>"$tmp/nowhere-v.err"
	st=$?
	ran=$((ran + 1))
	if [ "$st" = 0 ] || ! grep -q '^gyr: gpu.vulkan: a draw with nowhere to draw' "$tmp/nowhere-v.err"; then
		cat "$tmp/nowhere-v.out" "$tmp/nowhere-v.err"
		echo "FAIL  gpu nowhere (spirv): exit $st, without the message"
		fail=$((fail + 1))
	else
		echo "ok    gpu nowhere (spirv): a draw with no target and no window ends the program (exit $st)"
	fi
fi

echo "gpu: $ran runs, $fail failed"
[ "$fail" = 0 ]
