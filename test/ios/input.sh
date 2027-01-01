#!/bin/sh
# Exercise the exact iOS window callbacks with a C caller on an ARM64
# host. No display, simulator or Apple SDK is needed.
set -eu
gyr=$1
root=$2
case $(uname -s)-$(uname -m) in
Darwin-arm64|Linux-aarch64|Linux-arm64) ;;
*) echo "skip  iOS input: needs an AArch64 host C ABI"; exit 0 ;;
esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ios-input.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp "$root/test/ios/input.gyr.in" "$tmp/input.gyr"
# Compile the module's platform-independent files and its iOS callbacks
# explicitly. The Metal surface itself is exercised by the app test.
win=$root/std/win
"$gyr" build --lib --host native --std "$root/std" -o "$tmp/input.o" "$tmp/input.gyr" \
	"$win/app.ios.gyr" "$win/events.mobile.gyr" "$win/mobile.ios.gyr" "$win/win.gyr" "$win/desktop.gyr" "$win/keys.gyr" \
	"$win/scancodes.gyr" "$win/launch.host.gyr" "$win/clipboard_data.gyr" >/dev/null
${CC:-cc} -std=c11 -Wall -Wextra -Werror -I"$tmp" -I"$root/std/hal/ios" \
	"$root/test/ios/input.c" "$tmp/input.o" -o "$tmp/test"
bounded 20 "$tmp/test" || exit $?
echo "ok    iOS window input, resize, lifecycle and activation"

cp "$root/test/ios/mobile.gyr.in" "$tmp/mobile.gyr"
"$gyr" build --lib --release --host native --std "$root/std" -o "$tmp/mobile.o" "$tmp/mobile.gyr" \
	"$root/std/mobile/mobile.gyr" "$root/std/mobile/device.mobile.gyr" >/dev/null
${CC:-cc} -std=c11 -Wall -Wextra -Werror -I"$tmp" -I"$root/std/hal/ios" \
	"$root/test/ios/mobile.c" "$tmp/mobile.o" -o "$tmp/test-mobile"
bounded 20 "$tmp/test-mobile" || exit $?
echo "ok    iOS device information, battery, orientation, display controls and motion"
