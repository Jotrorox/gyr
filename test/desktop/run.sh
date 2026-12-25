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

sh "$root/test/desktop/check-physical.sh" || exit 1
# Pure checks of the Windows vsync policy run on all desktop hosts.
pacing=$root/test/hw/gpu/window_windows/src/pacing/pacing.gyr
case "$(uname -s)" in
    Linux) run_bounded 60 "$gyr" test --host native --wake epoll "$pacing" ;;
    *) run_bounded 60 "$gyr" test --host native "$pacing" ;;
esac
physical=${GYR_GPU_VENDOR:-}
if [ -n "$physical" ] || [ -n "${GYR_GPU_EVIDENCE:-}" ]; then
    case "$(uname -s):${GYR_DESKTOP_SMOKE:-0}:$physical" in
        MINGW*:1:?*|MSYS*:1:?*|CYGWIN*:1:?*) ;;
        *) echo "physical GPU evidence requires Windows, GYR_DESKTOP_SMOKE=1 and GYR_GPU_VENDOR" >&2; exit 1 ;;
    esac
    case "$physical" in
        4098|4318|32902) ;;
        *) echo "unsupported physical GPU vendor $physical" >&2; exit 1 ;;
    esac
    report=${GYR_GPU_EVIDENCE:-$tmp/hardware}
    . "$root/test/desktop/windows-evidence.sh"
    # Refuse stale evidence from a previous run.
    mkdir "$report" || exit 1
    printf 'commit=%s\nvendor=%s\n' "${GITHUB_SHA:-local}" "$physical" >"$report/manifest.txt" || exit 1
    windows_inventory || exit 1
fi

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

# Per-user directory lookups and a real second process forwarding files to
# the first run without a display. Cross-build the other desktop targets.
for target in windows-x86_64 linux-x86_64 linux-aarch64 macos-aarch64; do
    case "$target" in
        linux-*) run_bounded 60 "$gyr" build --host "$target" --wake epoll "$root/test/desktop/services.gyr" -o "$tmp/services-$target.exe" ;;
        *) run_bounded 60 "$gyr" build --host "$target" "$root/test/desktop/services.gyr" -o "$tmp/services-$target.exe" ;;
    esac
    run_bounded 60 "$gyr" build --host "$target" "$root/test/desktop/window.gyr" -o "$tmp/desktop-$target.exe"
done
case "$(uname -s) $(uname -m)" in
    "Darwin arm64") run_bounded 30 "$tmp/services-macos-aarch64.exe" ;;
    MINGW*|MSYS*|CYGWIN*) run_bounded 30 "$tmp/services-windows-x86_64.exe" ;;
    "Linux x86_64"|"Linux aarch64") run_bounded 30 "$tmp/services-linux-$(uname -m).exe" ;;
esac

for app in widgets arena relay code charts studio view plasma workspace windows; do
    run_bounded 300 "$gyr" build --host windows-x86_64 "$root/examples/$app" -o "$tmp/$app.exe"
done
run_bounded 300 "$gyr" build "$root/test/hw/gpu/window_windows" -o "$tmp/window.exe"
for arch in x86_64 aarch64; do
    run_bounded 90 "$gyr" build --host "linux-$arch" --wake epoll "$root/test/desktop/global-menu.gyr" -o "$tmp/menu-$arch"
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
        run_bounded 30 "$tmp/desktop-macos-aarch64.exe" --ignore a.txt gyr-test:sample -- --literal
        run_bounded 120 "$tmp/workspace" --smoke
        run_bounded 120 "$tmp/workspace" --popout-smoke
        run_bounded 120 "$tmp/window" smoke
        exit 0 ;;
    MINGW*|MSYS*|CYGWIN*)
        native=windows-x86_64
        ext=.exe
        if [ -n "$physical" ]; then
            windows_log window-services 30 "$tmp/desktop-$native.exe" --ignore a.txt gyr-test:sample -- --literal || exit 1
            windows_log workspace 120 "$tmp/workspace.exe" --smoke || exit 1
            windows_log popout 120 "$tmp/workspace.exe" --popout-smoke || exit 1
            windows_window && windows_verify || exit 1
            windows_log gpu-info 120 "$gyr" gpu info --shader-engine spirv || exit 1
        else
            run_bounded 30 "$tmp/desktop-$native.exe" --ignore a.txt gyr-test:sample -- --literal
            run_bounded 120 "$tmp/workspace.exe" --smoke
            run_bounded 120 "$tmp/workspace.exe" --popout-smoke
            run_bounded 120 "$tmp/window.exe" smoke
        fi ;;
    "Linux x86_64"|"Linux aarch64")
        native=linux-$(uname -m)
        ext=
        export SDL_AUDIO_DRIVER="${SDL_AUDIO_DRIVER:-dummy}"
        run_bounded 30 "$tmp/desktop-$native.exe" --ignore a.txt gyr-test:sample -- --literal
        run_bounded 120 "$tmp/$native"
        run_bounded 120 "$tmp/workspace-$(uname -m)" --smoke
        run_bounded 120 "$tmp/workspace-$(uname -m)" --popout-smoke ;;
    *) echo "unsupported desktop host" >&2; exit 1 ;;
esac
run_bounded 300 "$gyr" build --host "$native" --gpu-debug "$root/lib/gfx/tests/render" -o "$tmp/color$ext"
if [ -n "$physical" ]; then
    windows_log colour 120 "$tmp/color$ext" "$report/colour.png" || exit 1
    windows_verify "$report/colour.log" && test -s "$report/colour.png" || exit 1
else
    run_bounded 120 "$tmp/color$ext"
fi
# Exercise the real Vulkan loader and driver for this desktop, including
# explicit passes, queued uploads and the reload/inspection round trip.
if [ -n "$physical" ]; then
    windows_log gpu-suite 900 env GYR_GPU_SPIRV=1 sh "$root/test/gpu/run.sh" "$gyr" "$root" || exit 1
else
    GYR_GPU_SPIRV=1 sh "$root/test/gpu/run.sh" "$gyr" "$root" || exit 1
fi
for lib in game gui; do
    run_bounded 300 "$gyr" build --host "$native" "$root/test/$lib/check" -o "$tmp/$lib$ext"
    if [ -n "$physical" ]; then
        set -- "$tmp/$lib$ext"
        if [ "$lib" = gui ]; then
            set -- "$@" --compare "$root/test/gui/expected/widgets.png" "$report/gui.png"
        fi
        code=0
        bounded 120 "$@" >"$report/$lib.out" 2>"$report/$lib.log" || code=$?
        cat "$report/$lib.log"
        if [ "$code" != 0 ]; then cat "$report/$lib.out"; exit 1; fi
        windows_verify "$report/$lib.log" || exit 1
        cp "$report/$lib.out" "$tmp/$lib.out" || exit 1
    elif [ "$lib" = gui ]; then
        bounded 120 "$tmp/$lib$ext" --compare "$root/test/gui/expected/widgets.png" > "$tmp/$lib.out" || { cat "$tmp/$lib.out"; exit 1; }
    else
        run_bounded 120 "$tmp/$lib$ext" > "$tmp/$lib.out"
    fi
    expected=$root/test/$lib/expected/check.txt
    if [ "$lib" = gui ] && [ -z "$ext" ] && ! cmp -s "$expected" "$tmp/$lib.out"; then
        if awk -f "$blend" "$expected" "$tmp/$lib.out"; then
            echo "ok    Linux GUI matches within one step on blended samples"
            continue
        fi
    fi
    diff -u "$expected" "$tmp/$lib.out" || exit 1
done

if [ -n "$physical" ]; then
    test -s "$report/gui.png" || exit 1
    printf 'result=passed\n' >>"$report/manifest.txt" || exit 1
    echo "ok    physical Windows GPU, native window, colour, game and GUI"
fi
