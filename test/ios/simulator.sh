#!/bin/sh
# Opt-in live checks (GYR_IOS_SMOKE=1 ./test/run.sh ios). Use a new
# device and a private DerivedData folder, including on parallel runs.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
if [ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]; then
	echo "iOS Simulator tests need Apple silicon and Xcode" >&2
	exit 1
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ios-sim.XXXXXX")
id=
cleanup() {
	if [ -n "$id" ]; then
		bounded 60 xcrun simctl shutdown "$id" 2>/dev/null || :
		bounded 60 xcrun simctl delete "$id" || :
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
cd "$tmp"
export GYR_STD="$root/std" GYR_LIB="$root/lib" GYR_IOS_HEADLESS=1
bounded 60 xcrun simctl create "Gyr smoke $$" com.apple.CoreSimulator.SimDeviceType.iPhone-15 >device || exit $?
id=$(cat device)
export GYR_IOS_SIMULATOR="$id"
bounded 240 xcrun simctl bootstatus "$id" -b >boot.log || { cat boot.log; exit 1; }

# Cross the boundary in both directions. The executable's platform is
# IOSSIMULATOR, so the system linker and runtime check our object too.
cp "$root/test/ios/objects.gyr.in" objects.gyr
"$gyr" build --lib --release --target ios-sim-aarch64 objects.gyr -o libobjects.a
"$gyr" build --lib --release --target ios-sim-aarch64 "$root/test/host/ios_aarch64.gyr" -o probe.o
"$gyr" build --lib --release --target ios-sim-aarch64 "$root/test/ios/metal.gyr" -o metal.o
cat >caller.m <<'OBJC'
#import <Foundation/Foundation.h>
#include "probe.h"
#include "metal.h"

int main(void)
{
	@autoreleasepool {
		if (os_probe() != 0)
			return 1;
		uint32_t n = gyr_metal_pixels();
		printf("Metal readback: %u/3072 pixels match\n", (unsigned)n);
		return n == 3072 ? 0 : 1;
	}
}
OBJC
compile() {
	xcrun --sdk iphonesimulator clang -target arm64-apple-ios17.0-simulator -I. \
		-Wall -Wextra -Werror "$@"
}
compile "$root/test/ios/objects.c" libobjects.a -o abi
compile -fobjc-arc caller.m probe.o metal.o -framework Foundation -framework QuartzCore -framework Metal -o caller
bounded 60 xcrun simctl spawn "$id" "$PWD/abi" || exit $?
bounded 90 xcrun simctl spawn "$id" "$PWD/caller" || exit $?
echo 'ok    iOS Simulator static archive, sandbox, kqueue, UDP and Metal'

# Capture the app object before linking it with our deterministic clock
# and display driver in place of UIKit.
"$gyr" new Timers --template mobile
cp "$root/test/ios/timers.gyr" Timers/src/main.gyr
mkdir tools
for tool in xcodebuild codesign; do
	cp "$root/test/ios/tool.sh" tools/"$tool"
	chmod +x tools/"$tool"
done
PATH="$PWD/tools:$PATH" LOG="$PWD/tools.log" "$gyr" build Timers --release --bundle
cp Timers.app/Gyr timers.o
compile "$root/test/ios/timers.c" timers.o -o drive-clock
bounded 60 xcrun simctl spawn "$id" "$PWD/drive-clock" || exit $?
echo 'ok    iOS timers after suspension and executor shutdown'

wait_for() {
	i=0
	while ! grep -qx "$2" "$1" 2>/dev/null; do
		if [ "$i" -ge 30 ]; then
			echo "iOS: missing event '$2' in $1" >&2
			cat "$1" >&2 || :
			exit 1
		fi
		i=$((i + 1))
		sleep 1
	done
}

"$gyr" new Sound --template mobile
printf '\n[deps]\naudio = { lib = "audio" }\n' >>Sound/gyr.toml
cp "$root/test/ios/record.gyr.in" Sound/src/main.gyr
"$gyr" build --lib --release --target ios-sim-aarch64 Sound -o record.o
compile -DGYR_AUDIO=1 -I"$root/std/hal/ios" "$root/test/ios/record.c" record.o -o record-test
bounded 60 xcrun simctl spawn "$id" "$PWD/record-test" || exit $?
echo 'ok    iOS synthetic microphone callback, failed start and retry'

cp "$root/test/mobile/drain.gyr.in" Sound/src/drain.gyr
cp "$root/test/ios/audio.gyr.in" Sound/src/main.gyr
bounded 180 "$gyr" run Sound --release || exit $?
bounded 60 xcrun simctl get_app_container "$id" com.example.Sound data >container || exit $?
sound=$(cat container)/Documents/audio
wait_for "$sound" ready
# Launching Events suspends the playing app. Bring it back without
# relaunching it to check the original queues and a fresh open.
"$gyr" new Events --template mobile
cp "$root/test/ios/scene.gyr" Events/src/main.gyr
sed '/^\[app\]/a\
schemes = ["gyr-smoke"]
' Events/gyr.toml >manifest
mv manifest Events/gyr.toml
echo 'pub extern "C" fn add_points(score: u32, points: u32) -> u32 { score +% points }' >score.gyr
"$gyr" build --lib --release --target ios-sim-aarch64 score.gyr -o Events/libscore.a
printf '\n[c]\narchives = ["libscore.a"]\n' >>Events/gyr.toml
mkdir Events/assets
printf hello >Events/assets/message.txt
bounded 180 "$gyr" run Events --target ios-sim-aarch64 --release -- 'two words' || exit $?
bounded 60 xcrun simctl get_app_container "$id" com.example.Events data >container || exit $?
data=$(cat container)
events=$data/Documents/events
wait_for "$events" ready
bounded 60 xcrun simctl launch "$id" com.example.Sound || exit $?
wait_for "$sound" resumed
wait_for "$sound" closed
echo 'ok    iOS audio callbacks, microphone guard, foreground resume and reopen'
# The CLI launch has already run the timer, socket and asset checks.
# A fresh launch through XCTest exercises the cold-start URL queue.
bounded 30 xcrun simctl terminate "$id" com.example.Events || exit $?
"$gyr" new Controls --template mobile-gui
cp "$root/test/ios/controls.gyr.in" Controls/src/main.gyr
bounded 180 "$gyr" run Controls --release || exit $?
bounded 60 xcrun simctl get_app_container "$id" com.example.Controls data >container || exit $?
controls=$(cat container)/Documents/controls
wait_for "$controls" ready
cp -R "$root/test/ios/ui" .
bounded 240 xcodebuild -quiet -project ui/UITests.xcodeproj -scheme UITests -configuration Debug \
	-destination "id=$id" -derivedDataPath "$PWD/dd" -parallel-testing-enabled NO test >ui.log 2>&1 ||
	{ cat ui.log; cat "$events" "$controls"; exit 1; }
wait_for "$events" resumed
for event in ready reopened url down move up k inactive resumed; do
	grep -ixq "$event" "$events" || { cat "$events"; exit 1; }
done
# main returned. The UIKit process must still be alive.
bounded 30 xcrun simctl spawn "$id" launchctl list >processes || exit $?
grep -Eq '^[0-9]+[[:space:]].*UIKitApplication:com.example.Events\[' processes
echo 'ok    UIKit touch, keyboard, lifecycle, URL, timer, kqueue, UDP, bundle assets and app data'
wait_for "$controls" edited
wait_for "$controls" held
echo 'ok    GUI safe area, touch scrolling, keyboard focus and game long press'
sh "$root/test/ios/gfx.sh" "$gyr" "$root" live
