#!/bin/sh
# Close requests, native prompts, clipboard and file drags. All input
# and clipboard operations take place on a private Xvfb display.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
if [ "$1" != --private ]; then
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-close.XXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    bounded 300 "$1" build --host native --wake epoll "$root/examples/code" -o "$tmp/editor" || exit $?
    bounded 120 "$1" build --host native --wake epoll "$root/std/win/tests/transfer/smoke.gyr" -o "$tmp/probe" || exit $?
    # XDestroyWindow (xdotool windowclose) bypasses the application's
    # consent. Use WM_DELETE_WINDOW, even with no window manager installed.
    "${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$root/test/desktop/request-close.c" -lX11 -o "$tmp/request-close"
    bounded 240 xvfb-run -a -f "$tmp/xauthority" -s '-screen 0 1280x900x24' sh "$0" --private "$tmp" || exit $?
    exit
fi
[ "${XAUTHORITY:-}" = "$2/xauthority" ] || exit 1
cd "$2"
export HOME="$PWD" GYR_CODE_CONFIG="$PWD/config" SDL_VIDEO_DRIVER=x11 SDL_AUDIO_DRIVER=dummy
printf 'base\n' >active-test.txt
./editor "$PWD/active-test.txt" >log 2>&1 &
editor=$!
secondary=
source_pid=
target_pid=
cleanup() {
    if [ -n "$secondary" ]; then
        kill "$secondary" 2>/dev/null || :
    fi
    if [ -n "$editor" ]; then
        xwininfo -root -tree >&2 || :
        kill -KILL "$editor" 2>/dev/null || :
        wait "$editor" 2>/dev/null || :
    fi
    for pid in $source_pid $target_pid; do
        kill "$pid" 2>/dev/null || :
        reap "$pid" 3 || :
    done
    cat log
}
trap cleanup EXIT
wait_for_window() {
    attempt=0
    while [ "$attempt" -lt 250 ] && kill -0 "$editor" 2>/dev/null; do
        id=$(xwininfo -root -tree | awk -v title="$1" 'index($0, title) { print $1; exit }')
        # Some X11 setups leave _NET_WM_NAME at its initial value
        # while updating WM_NAME for a UTF-8 title. Check both properties.
        if [ -z "$id" ]; then id=$(xdotool search --onlyvisible --name "$1" 2>/dev/null | head -n 1); fi
        if [ -n "$id" ]; then printf '%s\n' "$id"; return 0; fi
        attempt=$((attempt + 1))
        sleep 0.1
    done
    echo "Missing desktop window $1" >&2
    return 1
}
ask_to_close() {
    ./request-close "$main"
    dialog=$(wait_for_window 'Unsaved changes')
    xdotool windowfocus "$dialog" sleep 0.2 key "$1"
}
main=$(wait_for_window 'active-test.txt')
xdotool windowfocus "$main" key ctrl+End type --delay 80 NEWTEXT
attempt=0
while ! grep -q NEWTEXT config/recovery-0.bin 2>/dev/null; do
    attempt=$((attempt + 1))
    [ "$attempt" -lt 200 ] && kill -0 "$editor" 2>/dev/null || exit 1
    sleep 0.1
done
ask_to_close Escape
attempt=0
while xwininfo -root -tree | grep -q 'Unsaved changes'; do
    attempt=$((attempt + 1))
    [ "$attempt" -lt 100 ] || exit 1
    sleep 0.1
done
kill -0 "$editor"
[ "$(cat active-test.txt)" = base ]
ask_to_close Return
reap "$editor" 15
editor=
printf 'base\nNEWTEXT' >expected.txt
cmp expected.txt active-test.txt
[ ! -e config/recovery-0.bin ] && [ -s config/window.json ] || exit 1
echo "ok    X11 close, cancel, save and recovery cleanup"

# One short line beyond 8 MiB triggers the indexed editor automatically.
# A private config keeps this run independent of the workspace above.
export GYR_CODE_CONFIG="$PWD/indexed-config"
awk 'BEGIN { for (i = 0; i < 131073; i++) printf "%063d\n", i }' >indexed-recovery.txt
cp indexed-recovery.txt expected-large.txt
wait_for_snapshot() {
    attempt=0
    while ! grep -Fq "$1" "$GYR_CODE_CONFIG"/indexed-*.gci 2>/dev/null; do
        attempt=$((attempt + 1))
        [ "$attempt" -lt 250 ] && kill -0 "$editor" 2>/dev/null || exit 1
        sleep 0.1
    done
}
./editor "$PWD/indexed-recovery.txt" >>log 2>&1 &
editor=$!
main=$(wait_for_window 'indexed-recovery.txt')
xdotool windowfocus "$main" key ctrl+End type --delay 80 checkpoint
wait_for_snapshot checkpoint
kill -KILL "$editor"
rc=0
reap "$editor" 5 || rc=$?
[ "$rc" -gt 128 ] || exit 1
editor=
cmp expected-large.txt indexed-recovery.txt

# Restore without a filename. Save after Undo and again after Redo so
# two shortcuts that silently do nothing cannot pass this check.
./editor >>log 2>&1 &
editor=$!
dialog=$(wait_for_window 'Recover unsaved changes')
xdotool windowfocus "$dialog" sleep 0.2 key Return
main=$(wait_for_window 'indexed-recovery.txt')
wait_for_saved() {
    attempt=0
    while ! cmp -s expected-large.txt indexed-recovery.txt || ls "$GYR_CODE_CONFIG"/indexed-*.gci >/dev/null 2>&1; do
        attempt=$((attempt + 1))
        [ "$attempt" -lt 250 ] && kill -0 "$editor" 2>/dev/null || exit 1
        sleep 0.1
    done
}
xdotool windowfocus "$main" sleep 0.2 key ctrl+z sleep 0.2 key ctrl+s
printf checkpoin >>expected-large.txt
wait_for_saved
xdotool key ctrl+shift+z sleep 0.2 key ctrl+s
printf t >>expected-large.txt
wait_for_saved
./request-close "$main"
reap "$editor" 15
editor=
[ -s "$GYR_CODE_CONFIG/indexed-session.bin" ] || exit 1
./editor >>log 2>&1 &
editor=$!
main=$(wait_for_window 'indexed-recovery.txt')
xdotool windowfocus "$main" sleep 0.2 type --delay 80 resumed
wait_for_snapshot resumed
ask_to_close Return
reap "$editor" 15
editor=
printf resumed >>expected-large.txt
cmp expected-large.txt indexed-recovery.txt
if ls "$GYR_CODE_CONFIG"/indexed-*.gci >/dev/null 2>&1; then exit 1; fi
echo "ok    X11 automatic indexed open, crash recovery, undo, redo, save and clean cursor restore"

# Multiple open requests for one large path share an independent window.
# Closing the workspace must leave the secondary editor alive and must
# not make its document the primary session on the next launch.
export GYR_CODE_CONFIG="$PWD/mixed-config"
cp indexed-recovery.txt 'secondary file.txt'
./editor "$PWD/active-test.txt" "$PWD/secondary file.txt" "$PWD/secondary file.txt" >>log 2>&1 &
editor=$!
main=$(wait_for_window 'active-test.txt')
other=$(wait_for_window 'secondary file.txt')
child_pid=$(xdotool getwindowpid "$other")
[ "$child_pid" -gt 1 ] && [ "$child_pid" != "$editor" ] || exit 1
secondary=$child_pid
./request-close "$main"
reap "$editor" 15
editor=
kill -0 "$secondary"
[ "$(xdotool search --onlyvisible --name 'secondary file.txt' | wc -l)" -eq 1 ] || exit 1
xdotool windowfocus "$other" key ctrl+End type --delay 80 secondary
xdotool key ctrl+s
printf secondary >>expected-large.txt
attempt=0
while ! cmp -s expected-large.txt 'secondary file.txt'; do
    attempt=$((attempt + 1))
    [ "$attempt" -lt 250 ] && kill -0 "$secondary" 2>/dev/null || exit 1
    sleep 0.1
done
./request-close "$other"
# The detached process belongs to the exited workspace, so we cannot wait(1) for it.
attempt=0
while kill -0 "$secondary" 2>/dev/null; do
    attempt=$((attempt + 1))
    [ "$attempt" -lt 150 ] || exit 1
    sleep 0.1
done
secondary=
cmp expected.txt active-test.txt
[ ! -e "$GYR_CODE_CONFIG/indexed-session.bin" ] || exit 1
echo "ok    X11 independent indexed window, duplicate path and workspace preservation"

bounded 15 ./probe --clipboard || exit $?
file="$PWD/file with spaces.txt"
printf 'sample\n' >"$file"
./probe --interactive "$file" >source.log 2>&1 &
source_pid=$!
source_window=$(bounded 12 xdotool search --all --onlyvisible --sync --pid "$source_pid" --name 'Transfer probe' || exit $?)
xdotool windowmove "$source_window" 40 100
./probe --interactive "$file" >target.log 2>&1 &
target_pid=$!
target_window=$(bounded 12 xdotool search --all --onlyvisible --sync --pid "$target_pid" --name 'Transfer probe' || exit $?)
xdotool windowmove "$target_window" 650 100
# Let SDL process focus and the first click before starting the drag.
xdotool windowfocus "$source_window" sleep 0.3 mousemove 160 185 sleep 0.2 click 1 sleep 0.3 mousedown 1 sleep 0.2
for x in 190 210 310 420 535 640 690 710 730 780; do
    xdotool mousemove "$x" 200 sleep 0.08
done
xdotool sleep 0.2 mouseup 1
attempt=0
while ! grep -Fxq "received $file" target.log; do
    attempt=$((attempt + 1))
    [ "$attempt" -lt 100 ] || { cat source.log target.log >&2; exit 1; }
    sleep 0.1
done
echo "ok    X11 file drag between two processes"
