#!/bin/sh
# Runs inside the Android driver test's private SDK. Test the public
# workflow from a single directory, with no edits between targets.
set -eu
gyr=$1
root=$2
tmp=$3
. "$root/test/timeout.sh"
export GYR_LIB="$root/lib" GYR_IOS_HEADLESS=1 XDG_CONFIG_HOME="$tmp/config"
unset GYR_IOS_SIMULATOR GYR_IOS_TEAM GYR_IOS_PROFILE GYR_IOS_SIGN_IDENTITY GYR_IOS_DEVICE
export LOG="$tmp/platform" DEVICES="$tmp/ios.json"
export HOME="$tmp/shared-home" GYR_CACHE="$tmp/shared-cache"
mkdir "$tmp/apple" "$HOME"
for tool in xcodebuild codesign ditto xcrun; do
	cp "$root/test/ios/tool.sh" "$tmp/apple/$tool"
	chmod +x "$tmp/apple/$tool"
done
export PATH="$tmp/apple:$PATH"
echo '{"devices":{"com.apple.CoreSimulator.SimRuntime.iOS-18-0":[{"udid":"sim","state":"Booted","deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-15"}]}}' >"$DEVICES"
printf 'phone-1\tdevice\n' >"$LOG.devices"
: >"$LOG.sha"

"$gyr" new Trail-App_2 --template mobile
cd Trail-App_2
grep -q '^identifier = "com.example.TrailApp2"$' gyr.toml
grep -q '^\[android\]$' gyr.toml
grep -q '^\[ios\]$' gyr.toml
mkdir assets
echo asset >assets/one.txt
cp src/main.gyr ../original.gyr
cp gyr.toml ../original.toml
bounded 120 "$gyr" run --target android || exit $?
bounded 120 "$gyr" run --target ios-sim-aarch64 || exit $?
bounded 120 "$gyr" package --target android || exit $?
bounded 120 "$gyr" package --target ios-aarch64 || exit $?
grep -q '^com.example.TrailApp2/org.gyr.GyrActivity$' "$LOG"
grep -q '^com.example.TrailApp2$' "$LOG"
grep -q signed Trail-App_2.apk
grep -q com.example.TrailApp2 Trail-App_2.ipa
cmp src/main.gyr ../original.gyr
cmp gyr.toml ../original.toml

# The lock covers all declared binaries. Each linker gets only the
# matching platform and architecture, including Simulator vs iPhone.
cat >>gyr.toml <<'TOML'
[c.android]
objects = ["native/{abi}/map.o"]
[c.ios]
archives = ["native/{target}/libmap.a"]
TOML
for platform in arm64-v8a x86_64; do
	mkdir -p "native/$platform"
	touch "native/$platform/map.o"
done
for platform in ios-aarch64 ios-sim-aarch64; do
	mkdir -p "native/$platform"
	touch "native/$platform/libmap.a"
done
"$gyr" check --target android
cp gyr.lock ../original.lock
[ "$(grep -c '^path = "native/' gyr.lock)" = 4 ]
for pair in android:arm64-v8a android-x86_64:x86_64 ios-sim-aarch64:ios-sim-aarch64 ios-aarch64:ios-aarch64; do
	target=${pair%:*}
	: >"$LOG"
	bounded 120 "$gyr" build --locked --bundle --target "$target" -o "$target" || exit $?
	[ "$(grep -c '/native/' "$LOG")" = 1 ]
	grep -q "/native/${pair#*:}/" "$LOG"
	cmp gyr.lock ../original.lock
done
# A single-platform project can put the same inputs in [c]. The lock
# must still cover the two files the iOS linker chooses between.
sed 's/^\[c\.ios\]$/[c]/' gyr.toml >common
mv common gyr.toml
"$gyr" check --locked --target ios-sim-aarch64
cmp gyr.lock ../original.lock
sed 's|{target}/libmap|{target}/{target}/libmap|' gyr.toml >bad
mv bad gyr.toml
if "$gyr" check --target ios-aarch64 >errors 2>&1; then exit 1; fi
grep -Fq 'only one {target}' errors
cmp gyr.lock ../original.lock
echo 'ok    one mobile project, run and package on both hosts and select native inputs from one lock'
