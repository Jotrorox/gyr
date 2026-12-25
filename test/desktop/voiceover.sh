#!/bin/sh
# Interactive macOS check. Never change VoiceOver or its security settings.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
speech=false
if [ "${1:-}" = --speech ]; then
    shift
    pgrep -x VoiceOver >/dev/null || { echo "Start VoiceOver first" >&2; exit 1; }
    speech=true
fi
gyr=${1:?usage: voiceover.sh [--speech] GYR}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ax.XXXXXX")
app=
cleanup() {
    if [ -n "$app" ]; then
        kill "$app" 2>/dev/null || :
        reap "$app" 4 || :
    fi
    rm -rf "$tmp"
}
trap cleanup EXIT
bounded 180 "$gyr" build --host native "$root/examples/widgets" -o "$tmp/widgets" || exit $?
bounded 90 xcrun swiftc "$root/test/desktop/ax-focus.swift" -o "$tmp/focus" || exit $?
"$tmp/widgets" &
app=$!
sleep 1
bounded 8 "$tmp/focus" "$app" activate || exit $?
check() {
    pattern=$1
    shift
    bounded 8 "$tmp/focus" "$app" "$@" || exit $?
    if "$speech"; then
        sleep 0.9
        pgrep -x VoiceOver >/dev/null || exit 1
        # Match only the expected phrase. Never print the user's speech history.
        bounded 7 osascript -e 'with timeout of 3 seconds' \
            -e 'tell application "VoiceOver" to get content of last phrase' \
            -e 'end timeout' | grep -Eiq "$pattern" || {
                echo "Missing VoiceOver announcement for $2" >&2
                exit 1
            }
    fi
}
check 'your name' AXTextField 'your name' '' 48
check 'orb' AXTextField 'your name' orb 31 15 11
check 'dark' AXCheckBox dark 1 48
check 'unchecked|not checked' AXCheckBox dark 0 49
check 'volume' AXSlider volume 40 48
check '42' AXSlider volume 42 124
check 'add a line' AXButton 'add a line' - 48
echo "ok    AppKit focus and values (VoiceOver speech checked: $speech)"
