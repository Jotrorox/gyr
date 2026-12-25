#!/bin/sh
# A private Wayland compositor and Mesa Vulkan. No real desktop, clipboard
# or sound device touched. Both the compositor and client have deadlines.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-wayland.XXXXXX") || exit 1
export XDG_RUNTIME_DIR="$tmp" WAYLAND_DISPLAY=gyr-smoke SDL_VIDEO_DRIVER=wayland SDL_AUDIO_DRIVER=dummy
# A headless compositor has no seat for GTK client-side decorations.
export SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR=0
weston --backend=headless-backend.so --socket="$WAYLAND_DISPLAY" --idle-time=0 > "$tmp/log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null; reap "$pid" 5; rm -rf "$tmp"' EXIT
n=0
while [ ! -S "$tmp/$WAYLAND_DISPLAY" ]; do
    n=$((n + 1))
    if [ "$n" -gt 100 ] || ! kill -0 "$pid" 2>/dev/null; then
        cat "$tmp/log"
        exit 1
    fi
    sleep 0.1
done
bounded 300 "$1" build --host native "$root/test/desktop/linux" -o "$tmp/window" || exit 1
bounded 120 "$tmp/window" || { cat "$tmp/log"; exit 1; }
bounded 300 "$1" build --host native "$root/examples/workspace" -o "$tmp/workspace" || exit 1
bounded 120 "$tmp/workspace" --smoke || { cat "$tmp/log"; exit 1; }
bounded 120 "$tmp/workspace" --popout-smoke || { cat "$tmp/log"; exit 1; }
