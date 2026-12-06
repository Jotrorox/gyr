#!/bin/sh
# lib/game at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples     lib/game/examples/bounce and lib/game/examples/arena,
#                    type-checked on every machine (and arena built/linked
#                    on macOS to catch framework/symbol regressions; their
#                    windows need a Mac's window server, which CI has not);
#   test/game/check  a game with no window (game.headless) off the
#                    screen: a frame's shapes, its 2D camera, a render
#                    texture drawn back as a linear and as an sRGB sprite,
#                    text and the input queries, held to
#                    expected/check.txt on msl (a Mac with a Metal device)
#                    and spirv (the same Mac with Homebrew's Vulkan loader
#                    and MoltenVK; GYR_GPU_SPIRV=0 skips it). No window
#                    opens.
#
# usage: sh test/game/run.sh GYR ROOT    (UPDATE=1 rewrites check.txt from
# msl)
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/game
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-game.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

# the examples, type-checked on every machine
for ex in bounce arena; do
	ran=$((ran + 1))
	if (cd "$root/lib/game/examples/$ex" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    game $ex: lib/game/examples/$ex checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		echo "FAIL  game $ex: lib/game/examples/$ex does not check"
		fail=$((fail + 1))
	fi
done

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
esac
if [ "$native" != macos-aarch64 ]; then
	echo "skip  game check: $(uname -s) $(uname -m) has no GPU engine here"
	echo "game: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# build and link the full arena demo into $tmp to catch framework/symbol regressions
ran=$((ran + 1))
if bounded 300 "$gyr" build --host macos-aarch64 "$root/lib/game/examples/arena" -o "$tmp/arena" >"$tmp/arena.build" 2>&1; then
	echo "ok    game arena: lib/game/examples/arena builds and links"
else
	sed 's/^/  /' "$tmp/arena.build"
	echo "FAIL  game arena: lib/game/examples/arena does not build"
	fail=$((fail + 1))
fi

# the headless check, on every engine the Mac has
check() {
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ] && [ "$2" = msl ]; then
		cp "$tmp/check-$2.out" "$here/expected/check.txt"
		echo "UPDATED test/game/expected/check.txt (msl)"
	elif cmp -s "$here/expected/check.txt" "$tmp/check-$2.out"; then
		echo "ok    game check ($2): every line as test/game/expected/check.txt"
	else
		echo "FAIL  game check ($2) against test/game/expected/check.txt:"
		diff "$here/expected/check.txt" "$tmp/check-$2.out" | sed 's/^/  /'
		fail=$((fail + 1))
	fi
}

run() {
	eng=$1
	if ! bounded 300 "$gyr" build --host macos-aarch64 --shader-engine "$eng" "$here/check" -o "$tmp/check-$eng" >"$tmp/check-$eng.build" 2>&1; then
		cat "$tmp/check-$eng.build"
		echo "FAIL  game check: test/game/check does not build on $eng"
		fail=$((fail + 1))
		return 1
	fi
	bounded 120 "$tmp/check-$eng" >"$tmp/check-$eng.out" 2>"$tmp/check-$eng.err"
	st=$?
	if [ "$st" != 0 ]; then
		cat "$tmp/check-$eng.err"
		echo "FAIL  game check ($eng): exit $st"
		fail=$((fail + 1))
		return 1
	fi
	return 0
}

if run msl && [ -s "$tmp/check-msl.out" ]; then
	check 1 msl
elif grep -q 'no device' "$tmp/check-msl.err" 2>/dev/null; then
	echo "skip  game check (msl): this Mac has no Metal device"
else
	echo "FAIL  game check (msl): nothing printed"
	fail=$((fail + 1))
fi

if [ "${GYR_GPU_SPIRV:-1}" = 0 ]; then
	echo "skip  game check (spirv): GYR_GPU_SPIRV=0"
elif [ ! -f /opt/homebrew/lib/libvulkan.1.dylib ] || [ ! -f /opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json ]; then
	echo "skip  game check (spirv): no Vulkan loader and MoltenVK in /opt/homebrew"
elif run spirv; then
	check 0 spirv
fi

echo "game: $ran runs, $fail failed"
[ "$fail" = 0 ]
