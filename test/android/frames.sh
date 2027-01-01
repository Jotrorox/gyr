#!/bin/sh
# Sample an already visible Gyr window. No installation, input injection,
# global tracing, stats reset or changes to the device's settings.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
: "${ANDROID_SERIAL:?Select a device from gyr android devices}"
id=${1:-com.example.DayHike}
case $id in *[!A-Za-z0-9._]*) echo 'Expected an Android application ID' >&2; exit 2 ;; esac
adb=adb
sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
if [ -n "$sdk" ] && [ -x "$sdk/platform-tools/adb" ]; then adb=$sdk/platform-tools/adb; fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-frames.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
device() { bounded 15 "$adb" -s "$ANDROID_SERIAL" shell "$@" </dev/null || exit $?; }
device dumpsys SurfaceFlinger --list >"$tmp/layers"
# Match both the plain layer names and the RequestedLayerState wrapper.
awk -v component="$id/org.gyr.GyrActivity" '
{
    sub(/^RequestedLayerState[{]/, "")
    sub(/[}].*$/, "")
    sub(/ parentId=.*/, "")
    sub(/\r$/, "")
    if (index($0, "VRI-" component "#") == 1 || index($0, component "#") == 1) print
}' "$tmp/layers" >"$tmp/names"

sample() {
    device dumpsys SurfaceFlinger --latency "$layer" >"$tmp/times"
    # Actual presentation timestamps. Omit unpresented/pending buffers.
    awk 'NF == 3 && $2 > 0 && $2 < 9e18 { print $2 }' "$tmp/times" | sort -n -u >"$tmp/$1"
}
find_layer() {
    layer=
    while IFS= read -r candidate; do
        case $candidate in *[!A-Za-z0-9._/#-]*) continue ;; esac
        layer=$candidate
        sample start
        if [ -s "$tmp/start" ]; then break; fi
        layer=
    done <"$tmp/names"
}
find_layer
# A newly created window can go idle before it has any presentation history.
if [ -z "$layer" ] && [ -s "$tmp/names" ]; then
    echo "Swipe the list once now to collect initial frames."
    sleep 4
    find_layer
fi
if [ -z "$layer" ]; then
    echo "No presentation timestamps for $id. Open it in the foreground on a device with SurfaceFlinger latency stats." >&2
    exit 1
fi
echo "Measuring $id on $ANDROID_SERIAL. Leave the screen still for 3 seconds."
sleep 3
sample idle
echo "Scroll continuously for 4 seconds. Keep the same window and orientation."
sleep 4
sample moving
if [ ! -s "$tmp/idle" ] || [ ! -s "$tmp/moving" ]; then
    echo 'Window disappeared or changed during the sample.' >&2
    exit 1
fi
awk -v end="$(tail -1 "$tmp/start")" '$1 > end { n++ } END { print "Idle frames in 3 seconds:", n+0 }' "$tmp/idle"
# SurfaceFlinger retains only a recent window of presentations. Do not
# include the pause between the idle sample and the first finger movement.
awk -v end="$(tail -1 "$tmp/idle")" '$1 > end { if (prev) print ($1-prev)/1000000; prev=$1 }' "$tmp/moving" |
    sort -n >"$tmp/ms"
awk '
{ ms[NR]=$1 }
END {
    if (NR < 2) { print "Too few frames. Try again while scrolling."; exit 1 }
    median = (ms[int((NR+1)/2)] + ms[int((NR+2)/2)]) / 2
    printf "Recent presentation intervals (%d)   median %.2f ms   p95 %.2f ms\n", NR, median, ms[int((NR*95+99)/100)]
}' "$tmp/ms"
