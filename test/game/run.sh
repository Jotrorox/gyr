#!/bin/sh
# lib/game at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples     examples/bounce and examples/arena,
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
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/game
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-game.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

# the examples, type-checked on every machine
for ex in bounce arena relay; do
	ran=$((ran + 1))
	if (cd "$root/examples/$ex" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    game $ex: examples/$ex checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		echo "FAIL  game $ex: examples/$ex does not check"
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
if bounded 300 "$gyr" build --host macos-aarch64 "$root/examples/arena" -o "$tmp/arena" >"$tmp/arena.build" 2>&1; then
	echo "ok    game arena: examples/arena builds and links"
else
	sed 's/^/  /' "$tmp/arena.build"
	echo "FAIL  game arena: examples/arena does not build"
	fail=$((fail + 1))
fi

# Run the three simulations without a display and exercise the offline
# atlas writer with a tiny uncompressed 1x1 24-bit TGA.
ran=$((ran + 1))
if bounded 300 "$gyr" build --release --bundle "$root/examples/relay" -o "$tmp/relay" &&
    bounded 60 "$tmp/relay/game" --headless; then
    echo "ok    game relay: simulations"
else
    echo "FAIL  game relay: release build or simulations"
    fail=$((fail + 1))
fi
ran=$((ran + 1))
printf '\000\000\002\000\000\000\000\000\000\000\000\000\001\000\001\000\030\040\000\000\377' >"$tmp/tile.tga"
if bounded 300 "$gyr" build "$root/lib/game/atlas" -o "$tmp/atlas" &&
    bounded 60 "$tmp/atlas" "$tmp/sheet.png" "$tmp/regions.json" "$tmp/tile.tga" "$tmp/tile.tga" &&
    [ -s "$tmp/sheet.png" ] && [ "$(cat "$tmp/regions.json")" = '[[1,1,1,1],[4,1,1,1]]' ]; then
    echo "ok    game atlas: packed regions"
else
    echo "FAIL  game atlas"
    fail=$((fail + 1))
fi

# Verify all sprite batches without imposing a machine-specific time gate.
ran=$((ran + 1))
if ! bounded 300 "$gyr" build --host macos-aarch64 "$root/lib/game/bench" -o "$tmp/bench" >"$tmp/bench.build" 2>&1; then
    cat "$tmp/bench.build"
    echo "FAIL  game sprite benchmark build"
    fail=$((fail + 1))
elif bounded 120 "$tmp/bench" >"$tmp/bench.out" 2>&1; then
    sed 's/^/ok    game /' "$tmp/bench.out"
elif grep -q 'no device' "$tmp/bench.out"; then
    echo "skip  game sprite benchmark: no device"
else
    cat "$tmp/bench.out"
    echo "FAIL  game sprite benchmark"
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
