#!/bin/sh
# A private bus keeps this test independent of the installed desktop shell.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-menu.XXXXXX")
pid=
cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || :
        reap "$pid" 5 || :
    fi
    rm -rf "$tmp"
}
trap cleanup EXIT
export SDL_VIDEO_DRIVER=x11 SDL_AUDIO_DRIVER=dummy
if [ "${1:-}" = --wayland ]; then
    shift
    export SDL_VIDEO_DRIVER=wayland SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR=0
fi
if [ "${1:-}" = --probe ]; then
    probe=${2:?supply a prebuilt Linux global-menu.gyr}
else
    gyr=${1:?usage: global-menu.sh [--wayland] GYR or global-menu.sh [--wayland] --probe PROGRAM}
    probe="$tmp/probe"
    bounded 90 "$gyr" build --host "linux-$(uname -m)" --wake epoll "$root/test/desktop/global-menu.gyr" -o "$probe" || exit 1
fi
set -- dbus-run-session -- "${PYTHON:-python3}" "$root/test/desktop/global-menu.py" "$probe"
if [ "$SDL_VIDEO_DRIVER" = wayland ]; then
    export XDG_RUNTIME_DIR="$tmp" WAYLAND_DISPLAY=gyr-menu GYR_MENU_LOG="$tmp/addresses"
    : >"$GYR_MENU_LOG"
    major=$(weston --version | sed -n 's/^weston \([0-9][0-9]*\)\..*/\1/p')
    includes=$(pkg-config --cflags "libweston-$major" wayland-server)
    # pkg-config supplies a list of separate compiler flags.
    # shellcheck disable=SC2086
    "${CC:-cc}" -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -fPIC -shared $includes \
        "$root/test/desktop/menu-compositor.c" -o "$tmp/menu.so"
    weston --no-config --backend=headless-backend.so --socket="$WAYLAND_DISPLAY" \
        --idle-time=0 --modules="$tmp/menu.so" >"$tmp/log" 2>&1 &
    pid=$!
    n=0
    while [ ! -S "$tmp/$WAYLAND_DISPLAY" ]; do
        n=$((n + 1))
        if [ "$n" -gt 100 ] || ! kill -0 "$pid" 2>/dev/null; then
            cat "$tmp/log" >&2
            exit 1
        fi
        sleep 0.1
    done
    bounded 45 "$@" || { cat "$tmp/log" "$GYR_MENU_LOG" >&2; exit 1; }
else
    unset GYR_MENU_LOG
    if [ -z "${DISPLAY:-}" ]; then set -- xvfb-run -a "$@"; fi
    bounded 45 "$@" || exit 1
fi
