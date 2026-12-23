#!/bin/sh
# Cross-build representative apps. GYR_DESKTOP_SMOKE=1 also exercises a
# real window, the driver's swapchain, input, and Vulkan offscreen tests.
# Use a disposable desktop; the Windows and Mac smoke modes set clipboard
# contents and post synthetic native events to their own window.
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-desktop.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

run_bounded() { bounded "$@" || exit 1; }

# Only these translucent UI samples may round one channel differently.
blend=$root/test/desktop/blend.awk
printf '%s\n' 'gui.check ghost at 147 128: 17 21 31 255' 'gui.check selection_wash at 20 49: 11 38 77 255' \
    'gui.check editor_selection at 37 144: 20 49 93 255' >"$tmp/ref"
sed 's/21 31/21 30/;s/11 38/10 38/;s/20 49 93/19 49 93/' "$tmp/ref" >"$tmp/rounded"
awk -f "$blend" "$tmp/ref" "$tmp/rounded" || exit 1
for change in 's/21 31/21 29/' 's/11 38/11 37/' 's/20 49 93/18 49 93/' 's/20 49 93/20 48 93/' 's/147 128/147 127/' '1d'; do
    sed "$change" "$tmp/ref" >"$tmp/wrong"
    if awk -f "$blend" "$tmp/ref" "$tmp/wrong"; then
        echo "FAIL  desktop accepted an unrelated pixel or layout change" >&2
        exit 1
    fi
done

for app in widgets arena relay code charts studio view plasma workspace windows; do
    run_bounded 300 "$gyr" build --host windows-x86_64 "$root/examples/$app" -o "$tmp/$app.exe"
done
run_bounded 300 "$gyr" build "$root/test/hw/gpu/window_windows" -o "$tmp/window.exe"
for arch in x86_64 aarch64; do
    run_bounded 300 "$gyr" build --host "linux-$arch" "$root/test/desktop/linux" -o "$tmp/linux-$arch"
    run_bounded 300 "$gyr" build --host "linux-$arch" "$root/examples/relay" -o "$tmp/relay-$arch"
    run_bounded 300 "$gyr" build --host "linux-$arch" "$root/examples/workspace" -o "$tmp/workspace-$arch"
done

if [ "${GYR_DESKTOP_SMOKE:-0}" != 1 ]; then
    echo "skip  native desktop smoke (set GYR_DESKTOP_SMOKE=1 on a desktop with GPU)"
    exit 0
fi
case "$(uname -s) $(uname -m)" in
    "Darwin arm64")
        run_bounded 300 "$gyr" build "$root/test/hw/gpu/window" -o "$tmp/window"
        run_bounded 300 "$gyr" build "$root/examples/workspace" -o "$tmp/workspace"
        run_bounded 120 "$tmp/workspace" --smoke
        run_bounded 120 "$tmp/window" smoke
        exit 0 ;;
    MINGW*|MSYS*|CYGWIN*)
        native=windows-x86_64
        ext=.exe
        run_bounded 120 "$tmp/workspace.exe" --smoke
        run_bounded 120 "$tmp/window.exe" smoke > "$tmp/windows.log" || exit 1
        cat "$tmp/windows.log"
        if [ -n "${GYR_GPU_VENDOR:-}" ] && ! grep -q "^Vulkan vendor $GYR_GPU_VENDOR " "$tmp/windows.log"; then
            echo "wrong Vulkan adapter, expected vendor $GYR_GPU_VENDOR" >&2
            exit 1
        fi ;;
    "Linux x86_64"|"Linux aarch64")
        native=linux-$(uname -m)
        ext=
        export SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-dummy}"
        run_bounded 120 "$tmp/$native"
        run_bounded 120 "$tmp/workspace-$(uname -m)" --smoke ;;
    *) echo "unsupported desktop host" >&2; exit 1 ;;
esac
# Exercise the real Vulkan loader and driver for this desktop, including
# explicit passes, queued uploads and the reload/inspection round trip.
GYR_GPU_SPIRV=1 sh "$root/test/gpu/run.sh" "$gyr" "$root" || exit 1
for lib in game gui; do
    run_bounded 300 "$gyr" build --host "$native" "$root/test/$lib/check" -o "$tmp/$lib$ext"
    run_bounded 120 "$tmp/$lib$ext" > "$tmp/$lib.out"
    expected=$root/test/$lib/expected/check.txt
    if [ "$lib" = gui ] && [ -z "$ext" ] && ! cmp -s "$expected" "$tmp/$lib.out"; then
        if awk -f "$blend" "$expected" "$tmp/$lib.out"; then
            echo "ok    Linux GUI matches within one step on blended samples"
            continue
        fi
    fi
    diff -u "$expected" "$tmp/$lib.out" || exit 1
done
