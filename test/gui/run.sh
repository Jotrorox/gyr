#!/bin/sh
# lib/gui at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples    check every GUI example, link the desktop demos on
#                   macOS and exercise the workspace with no window
#   test/gui/debug  frames left unbalanced, past a cap and asked too early, built with
#                   --debug (gui's report on stderr, held to
#                   expected/debug.txt) and without (stderr empty);
#   lib/gui/bench   the frame benchmark (the studio's frame, timed with
#                   no window): built and run for a few frames on a Mac
#                   with a GPU, so that it keeps building and running
#                   (its times are not held to anything);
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
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/gui
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-gui.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
ran=0

# the examples and the benchmark, type-checked on every machine
for dir in examples/datagrid examples/widgets examples/workspace examples/hud examples/studio examples/windows examples/code examples/charts lib/gui/bench; do
	ex=${dir##*/}
	ran=$((ran + 1))
	if (cd "$root/$dir" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    gui $ex: $dir checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		echo "FAIL  gui $ex: $dir does not check"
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

# Exercise the editor's exact argv, working directory and output handling
# against this build of gyr. All generated images stay in the fixture.
ran=$((ran + 1))
if bounded 30 "$gyr" new "$tmp/sample" >/dev/null &&
	mkdir "$tmp/sample/tests" &&
	cp "$root/test/manifest/pins.gyr" "$tmp/pins.gyr" &&
	printf '%s\n' '#[test] fn one() {}' '#[test] fn two() {}' >"$tmp/sample/tests/some.gyr" &&
	bounded 120 env GYR_CODE_TEST_BIN="$gyr" GYR_CODE_SAMPLE="$tmp/sample" \
		"$gyr" test --until 90s "$root/examples/code/src/workbench/workbench.gyr" >"$tmp/workbench.log" 2>&1; then
	echo "ok    gui code compiler commands"
else
	cat "$tmp/workbench.log" 2>/dev/null
	echo "FAIL  gui code compiler commands"
	fail=$((fail + 1))
fi

# Check the actual client against this compiler with an unsaved module
# in an inactive tab and a private copy of the two-module fixture.
ran=$((ran + 1))
if cp -R "$root/test/lsp/single" "$tmp/client" &&
	bounded 90 env GYR="$gyr" GYR_CODE_LSP="$tmp/client" \
		"$gyr" test --until 45s "$root/examples/code/src/lsp/lsp.gyr" >"$tmp/client.log" 2>&1; then
	echo "ok    gui code language client"
else
	cat "$tmp/client.log" 2>/dev/null
	echo "FAIL  gui code language client"
	fail=$((fail + 1))
fi

# build and link the desktop demos into $tmp to catch regressions
for ex in datagrid studio windows code charts workspace; do
	ran=$((ran + 1))
	if bounded 300 "$gyr" build --host macos-aarch64 "$root/examples/$ex" -o "$tmp/$ex" >"$tmp/$ex.build" 2>&1; then
		echo "ok    gui $ex: examples/$ex builds and links"
	else
		sed 's/^/  /' "$tmp/$ex.build"
		echo "FAIL  gui $ex: examples/$ex does not build"
		fail=$((fail + 1))
	fi
done

# Drive the editor without opening a native window.
ran=$((ran + 1))
setup="$tmp/clangd setup"
if mkdir "$tmp/previews" &&
    mkdir -p "$setup/single/build-debug" "$setup/multiple/build-debug" "$setup/multiple/out" \
        "$setup/configured/build-debug" "$setup/meson" "$setup/cmake" &&
    touch "$setup/multiple/clangd" "$setup/single/build-debug/compile_commands.json" "$setup/multiple/build-debug/compile_commands.json" \
        "$setup/multiple/out/compile_commands.json" "$setup/configured/build-debug/compile_commands.json" \
        "$setup/configured/.clangd" "$setup/meson/meson.build" "$setup/cmake/CMakeLists.txt" &&
    printf first >"$tmp/previews/one.gyr" &&
    printf second >"$tmp/previews/two.gyr" &&
    bounded 30 env GYR_CODE_CONFIG="$tmp/code-config" GYR_CODE_PREVIEWS="$tmp/previews" GYR_CODE_CLANGD_SETUP="$setup" "$tmp/code" --headless; then
    echo "ok    gui code interactions"
else
    echo "FAIL  gui code interactions"
    fail=$((fail + 1))
fi

# Editor modules run without opening a native window.
for module in commands config files git navigation recovery search syntax tabs term themes workspace; do
    ran=$((ran + 1))
    if bounded 60 "$gyr" test "$root/examples/code/src/$module/$module.gyr" >"$tmp/code-$module.log" 2>&1; then
        echo "ok    gui code $module"
    else
        cat "$tmp/code-$module.log"
        echo "FAIL  gui code $module"
        fail=$((fail + 1))
    fi
done

# Drive the workspace without opening a native window.
ran=$((ran + 1))
if bounded 30 "$tmp/workspace" --headless; then
    echo "ok    gui workspace interactions"
else
    echo "FAIL  gui workspace interactions"
    fail=$((fail + 1))
fi

# the frame benchmark, a few frames of each case
ran=$((ran + 1))
if ! bounded 300 "$gyr" build --host macos-aarch64 "$root/lib/gui/bench" -o "$tmp/bench" >"$tmp/bench.build" 2>&1; then
	sed 's/^/  /' "$tmp/bench.build"
	echo "FAIL  gui bench: lib/gui/bench does not build"
	fail=$((fail + 1))
elif bounded 120 "$tmp/bench" 20 >"$tmp/bench.out" 2>&1 && [ "$(grep -c 'mouse moves owe a frame' "$tmp/bench.out")" = 7 ]; then
	echo "ok    gui bench: lib/gui/bench runs its seven cases"
elif grep -q 'no device' "$tmp/bench.out"; then
	echo "skip  gui bench: this Mac has no Metal device"
else
	sed 's/^/  /' "$tmp/bench.out"
	echo "FAIL  gui bench: lib/gui/bench did not run its seven cases"
	fail=$((fail + 1))
fi

# gui's report: on stderr in a debug build, nowhere in another
for mode in debug release; do
	ran=$((ran + 1))
	flag=
	[ "$mode" = debug ] && flag=--debug
	# shellcheck disable=SC2086
	if ! bounded 300 "$gyr" build --host macos-aarch64 $flag "$here/debug" -o "$tmp/debug-$mode" >"$tmp/debug-$mode.build" 2>&1; then
		sed 's/^/  /' "$tmp/debug-$mode.build"
		echo "FAIL  gui debug ($mode): test/gui/debug does not build"
		fail=$((fail + 1))
		continue
	fi
	bounded 60 "$tmp/debug-$mode" >"$tmp/debug-$mode.out" 2>"$tmp/debug-$mode.err"
	st=$?
	if [ "$mode" = debug ]; then
		want=$here/expected/debug.txt
	else
		want=/dev/null
	fi
	if [ "$st" = 0 ] && [ "$mode" = debug ] && [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/debug-$mode.err" "$want"
		echo "UPDATED test/gui/expected/debug.txt"
	elif [ "$st" = 0 ] && cmp -s "$want" "$tmp/debug-$mode.err"; then
		echo "ok    gui debug ($mode): stderr as $([ "$mode" = debug ] && echo test/gui/expected/debug.txt || echo nothing)"
	else
		diff "$want" "$tmp/debug-$mode.err" | sed 's/^/  /'
		echo "FAIL  gui debug ($mode): exit $st, stderr differs"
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
