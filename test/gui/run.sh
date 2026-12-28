#!/bin/sh
# lib/gui at run time (golden cases cannot skip by platform, so this is a
# script step):
#
#   the examples    check every GUI example, link desktop demos and exercise
#                   the editor, studio and workspace with no window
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
# usage: sh test/gui/run.sh GYR ROOT    (UPDATE=1 rewrites check.txt and widgets.png from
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
for dir in examples/datagrid examples/widgets examples/workspace examples/irc_chat examples/hud examples/studio examples/windows examples/code examples/charts lib/gui/bench; do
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

ext=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux x86_64"|"Linux aarch64") native=linux-$(uname -m) ;;
MINGW*|MSYS*|CYGWIN*) native=windows-x86_64; ext=.exe ;;
*) echo "skip  native GUI suite on $(uname -s) $(uname -m)"; exit "$fail" ;;
esac

# Keep the optional Windows software driver local to this suite. Even a
# headless invocation of a GUI executable imports the Vulkan loader.
if [ "$native" = windows-x86_64 ] && [ -n "${GYR_GUI_SWIFTSHADER:-}" ]; then
	for f in vulkan-1.dll vk_swiftshader.dll vk_swiftshader_icd.json; do
		cp "$GYR_GUI_SWIFTSHADER/$f" "$tmp/" || exit 1
	done
	VK_DRIVER_FILES=$(cygpath -m "$tmp/vk_swiftshader_icd.json") || exit 1
	export VK_DRIVER_FILES VK_ICD_FILENAMES="$VK_DRIVER_FILES"
fi

# build and link the desktop demos into $tmp to catch regressions
demos="studio code workspace irc_chat"
if [ "$native" = macos-aarch64 ]; then demos="$demos datagrid windows charts"; fi
for ex in $demos; do
	ran=$((ran + 1))
	if bounded 300 "$gyr" build --host "$native" "$root/examples/$ex" -o "$tmp/$ex$ext" >"$tmp/$ex.build" 2>&1; then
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
    bounded 45 env GYR_CODE_CONFIG="$tmp/code-config" GYR_CODE_PREVIEWS="$tmp/previews" GYR_CODE_CLANGD_SETUP="$setup" "$tmp/code$ext" --headless; then
    echo "ok    gui code interactions"
else
    echo "FAIL  gui code interactions"
    fail=$((fail + 1))
fi

# A missing indexed document must never start a window or report success.
ran=$((ran + 1))
bounded 30 "$tmp/code$ext" --large >"$tmp/large-usage.log" 2>&1
if [ "$?" = 1 ]; then
    echo "ok    gui code --large requires a path"
else
    echo "FAIL  gui code --large without a path"
    fail=$((fail + 1))
fi

# Editor modules run without opening a native window.
modules="commands config files git navigation recovery search syntax tabs term themes workspace"
if [ "$native" = windows-x86_64 ]; then
    # POSIX-only file, Git and shell fixtures run on Linux and macOS.
    modules="commands config navigation recovery syntax tabs themes"
fi
for module in $modules; do
    ran=$((ran + 1))
    if (cd "$root/examples/code" && bounded 60 "$gyr" test --host "$native" "src/$module/$module.gyr") >"$tmp/code-$module.log" 2>&1; then
        echo "ok    gui code $module"
    else
        cat "$tmp/code-$module.log"
        echo "FAIL  gui code $module"
        fail=$((fail + 1))
    fi
done

for demo in studio workspace irc_chat; do
    ran=$((ran + 1))
    set -- --headless
    if [ "$demo" = irc_chat ]; then set -- "$@" "$tmp"; fi
    if bounded 45 "$tmp/$demo$ext" "$@"; then
        echo "ok    gui $demo interactions"
    else
        echo "FAIL  gui $demo interactions"
        fail=$((fail + 1))
    fi
done

# Reuse the same full-frame reference on Windows CI without a display.
if [ "$native" = windows-x86_64 ] && [ -n "${GYR_GUI_SWIFTSHADER:-}" ]; then
	ran=$((ran + 1))
	if bounded 300 "$gyr" build --host "$native" "$here/check" -o "$tmp/shot.exe" &&
		bounded 120 "$tmp/shot.exe" --compare "$here/expected/widgets.png" >"$tmp/shot.txt" &&
		diff -u "$here/expected/check.txt" "$tmp/shot.txt"; then
		echo "ok    gui Windows SwiftShader frame"
	else
		cat "$tmp/shot.txt" 2>/dev/null
		echo "FAIL  gui Windows SwiftShader frame"
		fail=$((fail + 1))
	fi
fi

# Native compiler/LSP fixtures and Metal/MoltenVK rendering on the Mac.
# Linux and Windows run their Vulkan comparisons in the desktop suite.
if [ "$native" != macos-aarch64 ]; then
    echo "gui: $ran runs, $fail failed"
    exit "$fail"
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

# the frame benchmark, a few frames of each case
ran=$((ran + 1))
if ! bounded 300 "$gyr" build --host macos-aarch64 "$root/lib/gui/bench" -o "$tmp/bench" >"$tmp/bench.build" 2>&1; then
	sed 's/^/  /' "$tmp/bench.build"
	echo "FAIL  gui bench: lib/gui/bench does not build"
	fail=$((fail + 1))
elif bounded 120 "$tmp/bench" 20 >"$tmp/bench.out" 2>&1 && [ "$(grep -c 'mouse moves owe a frame' "$tmp/bench.out")" = 13 ]; then
	echo "ok    gui bench: lib/gui/bench runs its 13 cases"
elif grep -q 'no device' "$tmp/bench.out"; then
	echo "skip  gui bench: this Mac has no Metal device"
else
	sed 's/^/  /' "$tmp/bench.out"
	echo "FAIL  gui bench: lib/gui/bench did not run its 13 cases"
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
	mode=--compare
	if [ "${UPDATE:-0}" = 1 ] && [ "$eng" = msl ]; then mode=--write-reference; fi
	bounded 120 "$tmp/check-$eng" "$mode" "$here/expected/widgets.png" >"$tmp/check-$eng.out" 2>"$tmp/check-$eng.err"
	st=$?
	if [ "$st" != 0 ]; then
		cat "$tmp/check-$eng.out" "$tmp/check-$eng.err"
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
