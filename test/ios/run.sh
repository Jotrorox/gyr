#!/bin/sh
# Exercise the CLI and project schema on any POSIX host. Use a private
# PATH for the tool protocol, then real SDKs when available on a Mac.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ios.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export GYR_STD="$root/std" GYR_LIB="$root/lib" XDG_CONFIG_HOME="$tmp/private config"
unset GYR_IOS_SIMULATOR GYR_IOS_TEAM GYR_IOS_PROFILE GYR_IOS_SIGN_IDENTITY GYR_IOS_HEADLESS GYR_IOS_DEVICE
fail() { echo "FAIL  iOS: $*" >&2; exit 1; }
reject() {
	message=$1
	shift
	if "$@" >"$tmp/error" 2>&1; then fail "unexpected success: $*"; fi
	grep -Fq -- "$message" "$tmp/error" || { cat "$tmp/error"; fail "expected '$message'"; }
}

"$gyr" new Mobile_Example --template mobile
grep -q '^host = "ios-sim-aarch64"$' Mobile_Example/gyr.toml
grep -q '^identifier = "com.example.MobileExample"$' Mobile_Example/gyr.toml
grep -q '^minimum_version = "17.0"$' Mobile_Example/gyr.toml
"$gyr" fmt --check Mobile_Example/src/main.gyr
"$gyr" check --verify Mobile_Example
"$gyr" ir --verify Mobile_Example >program.ir
grep -q 'exec.full.gyr_frame() start export c_callback' program.ir
"$gyr" build --asm --release --target ios-aarch64 Mobile_Example >asm
grep -q 'gyr_frame' asm
"$gyr" size Mobile_Example >sizes
grep -q 'ios-sim-aarch64 image: Mach-O 64 object' sizes
grep -q 'wake source: kqueue' sizes
reject 'already holds a project' "$gyr" new Mobile_Example --template mobile
reject 'mobile needs' "$gyr" new Wrong --template mobile --host linux-aarch64
reject 'desktop host' "$gyr" new Wrong --target ios-aarch64 --template desktop
reject 'multiple project templates' "$gyr" new Wrong --template mobile --template game2d
reject 'iOS device app' "$gyr" package Mobile_Example --target ios-sim-aarch64
reject 'iOS device app' "$gyr" package Mobile_Example --target wasm32
echo 'ok    mobile starter, command selection and executor'

"$gyr" new Checklist --template mobile-gui
"$gyr" new Rally --target ios-aarch64 --template game2d
grep -q '^host = "ios-sim-aarch64"$' Checklist/gyr.toml
grep -q '^gui = { lib = "gui" }$' Checklist/gyr.toml
grep -q '^host = "ios-aarch64"$' Rally/gyr.toml
grep -q '^game = { lib = "game" }$' Rally/gyr.toml
grep -q '^audio = { lib = "audio" }$' Rally/gyr.toml
reject 'mobile-gui needs' "$gyr" new Wrong --template mobile-gui --host linux-aarch64
for project in Checklist Rally; do
	grep -q "^identifier = \"com.example.$project\"$" "$project/gyr.toml"
	"$gyr" fmt --check "$project/src/main.gyr"
	for target in ios-aarch64 ios-sim-aarch64; do
		"$gyr" size --verify --release --target "$target" "$project" >sizes
		grep -q '^imports: .*_gyr_ios_open' sizes
		grep -q '^imports: .*_gyr_ios_haptic' sizes
		grep -q '^imports: .*_MTLCreateSystemDefaultDevice' sizes
		if [ "$project" = Checklist ]; then
			grep -q '^imports: .*_gyr_ios_keyboard' sizes
			! grep -q '_AudioQueue' sizes || fail 'GUI starter pulled in audio'
		else
			grep -q '^imports: .*_AudioQueueNewOutput' sizes
			grep -q '^imports: .*_gyr_ios_audio_prepare' sizes
			! grep -q '_AudioQueueNewInput' sizes || fail 'game starter pulled in recording'
		fi
	done
done
"$gyr" check --verify --target ios-sim-aarch64 "$root/examples/hud"
echo 'ok    GUI and game starters for iOS device and Simulator'

"$gyr" new Sound --template mobile
printf '\n[deps]\naudio = { lib = "audio" }\n' >>Sound/gyr.toml
cp "$root/test/mobile/drain.gyr.in" Sound/src/drain.gyr
cp "$root/test/ios/audio.gyr.in" Sound/src/main.gyr
"$gyr" fmt --check Sound/src/main.gyr
for target in ios-aarch64 ios-sim-aarch64; do
	"$gyr" size --verify --release --target "$target" Sound >sizes
	for symbol in AudioQueueNewOutput AudioQueueNewInput gyr_ios_microphone gyr_ios_audio_queue; do
		grep -q "^imports: .*_$symbol" sizes || fail "$target missing $symbol"
	done
done
echo 'ok    iOS AudioQueue playback, microphone and session imports'

"$gyr" new Phone --target ios_aarch64
grep -q '^host = "ios-aarch64"$' Phone/gyr.toml
echo 'pub extern "C" fn gyr_frame() {}' >Phone/src/main.gyr
cp Phone/gyr.toml base
bad_config() {
	sed '/^\[ios\]/,$d' base >Phone/gyr.toml
	printf '[ios]\n%s\n' "$2" >>Phone/gyr.toml
	reject "$1" "$gyr" check Phone
}
bad_config 'unknown key' 'orientaton = "portrait"'
bad_config 'duplicate [ios] key' 'minimum_version = "17.0"
minimum_version = "17.1"'
bad_config 'duplicate or incomplete [ios]' '[ios]'
bad_config 'a string' 'minimum_version = 17'
for v in '' 13.9 17.256 17.0.256 65536.0 .2 17. 17..1 17.1.0.0 17beta; do
	bad_config 'needs iOS 14.0' "minimum_version = \"$v\""
done
bad_config 'at least one orientation' 'orientations = []'
bad_config 'duplicate orientation' 'orientations = ["portrait", "portrait"]'
bad_config 'unknown orientation' 'orientations = ["up"]'
bad_config 'orientations' 'orientations = "portrait"'
bad_config 'a string' 'microphone_usage = true'
bad_config 'nonblank text' 'microphone_usage = "  "'
bad_config 'nonblank text' 'microphone_usage = "first\nsecond"'
bad_config 'IOS_USAGE_MAX' "microphone_usage = \"$(printf '%0513d' 1)\""
bad_config 'duplicate [ios] key' 'microphone_usage = "A"
microphone_usage = "B"'
bad_config 'a string' 'motion_usage = false'
bad_config 'motion_usage needs nonblank text' 'motion_usage = "  "'
bad_config 'motion_usage needs nonblank text' 'motion_usage = "first\nsecond"'
bad_config 'IOS_USAGE_MAX' "motion_usage = \"$(printf '%0513d' 1)\""
bad_config 'duplicate [ios] key' 'motion_usage = "A"
motion_usage = "B"'
cat >Phone/gyr.toml <<'TOML'
[target]
host = "ios-sim-aarch64"
[app]
name = "A & B $(PRODUCT_NAME)"
identifier = "org.example.phone"
version = "1.2.3"
extensions = ["note"]
schemes = ["phone-demo"]
[ios]
minimum_version = "17.2"
orientations = ["landscape-left", "portrait", "landscape-right", "portrait-upside-down"]
TOML
mkdir -p 'Phone/assets/space dir'
echo hello >'Phone/assets/space dir/data.txt'
echo 'fn main() {}' >Phone/src/main.gyr
reject 'async fn main()' "$gyr" build Phone
printf 'pub extern "C" fn gyr_frame() {}\nasync fn main() {}\n' >Phone/src/main.gyr
reject 'choose one entry point' "$gyr" build Phone
echo 'pub extern "C" fn gyr_frame(x: u32) -> u32 { x }' >Phone/src/main.gyr
reject 'without parameters' "$gyr" build Phone
echo 'pub extern "C" fn gyr_frame() {}' >Phone/src/main.gyr
reject 'gyr build --asm' "$gyr" run Phone --asm
reject 'cannot specify both' "$gyr" check Phone --host linux-aarch64 --target ios-aarch64
reject 'Xcode on macOS' env PATH="$tmp/empty" "$gyr" build Phone
echo 'ok    iOS manifest validation and entry-point diagnostics'

# Let the bundled PNG encoder supply a real 1024px RGB icon. Xcode
# should produce the smaller sizes, and the driver should track the input.
sed '/^version/a\
icon = "icon.png"
' Phone/gyr.toml >with-icon
cp Phone/gyr.toml without-icon
cp with-icon Phone/gyr.toml
cp "$root/test/gui/expected/widgets.png" Phone/icon.png
reject '1024 by 1024' "$gyr" check Phone
case $(uname -s)-$(uname -m) in
Darwin-arm64|Linux-aarch64|Linux-x86_64)
	mkdir -p Image/src
	cp "$root/test/ios/icon.gyr.in" Image/src/main.gyr
	printf '[project]\nname = "icon"\n[target]\nhost = "native"\n[deps]\nimg = { lib = "img" }\n' >Image/gyr.toml
	bounded 120 "$gyr" run --release Image || exit $?
	mv icon.png Phone/
	"$gyr" check Phone
	grep -q 'path = "icon.png"' Phone/gyr.lock ;;
*) cp without-icon Phone/gyr.toml ;;
esac

mkdir -p 'tools' 'build dir'
for tool in xcodebuild codesign xcrun xcode-select ditto open; do
	cp "$root/test/ios/tool.sh" tools/"$tool"
	chmod +x tools/"$tool"
done
export LOG="$tmp/log" DEVICES="$tmp/devices"
cat >"$DEVICES" <<'JSON'
{"devices":{
"com.apple.CoreSimulator.SimRuntime.tvOS-28-0":[{"udid":"tv","state":"Booted","deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-18"}],
"com.apple.CoreSimulator.SimRuntime.iOS-17-1":[{"udid":"old","state":"Booted","deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-15"}],
"com.apple.CoreSimulator.SimRuntime.iOS-18-0":[{"udid":"current","state":"Booted","deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-15"}],
"com.apple.CoreSimulator.SimRuntime.iOS-27-1":[{"udid":"pad","state":"Booted","deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPad-Pro"},{"udid":"missing","state":"Booted","isAvailable":false,"deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-17"},{"udid":"new","state":"Shutdown","isAvailable":true,"deviceTypeIdentifier":"com.apple.CoreSimulator.SimDeviceType.iPhone-17"}]
}}
JSON
(
	PATH=$tmp/tools:$PATH
	export PATH TMPDIR="$tmp/build dir"
	export DEVELOPER_DIR="$tmp/Selected Xcode.app/Contents/Developer"
	mkdir -p "$DEVELOPER_DIR/Applications/Simulator.app"
	: >log
	"$gyr" build Sound -o Playback.app
	grep -q '^GYR_LDFLAGS=.*,-framework,AudioToolbox' log
	grep -q '^GYR_LDFLAGS=.*,-framework,AVFAudio' log
	grep -qx 'GCC_PREPROCESSOR_DEFINITIONS=GYR_AUDIO=1' log
	! grep -q 'NSMicrophoneUsageDescription' Playback.app/Info.plist || fail 'unexpected microphone usage'
	! grep -Eq 'CoreMotion|GYR_MOTION' log || fail 'unexpected motion bridge'
	! grep -q 'NSMotionUsageDescription' Playback.app/Info.plist || fail 'unexpected motion usage'
	sed '/^\[ios\]/a\
motion_usage = "Tilt & steer $(PRODUCT_NAME)"\
microphone_usage = "Record voice & $(PRODUCT_NAME)"
' Sound/gyr.toml >manifest
	mv manifest Sound/gyr.toml
	"$gyr" build Sound -o Capture.app
	grep -qx 'GCC_PREPROCESSOR_DEFINITIONS=GYR_AUDIO=1 GYR_MICROPHONE=1 GYR_MOTION=1' log
	grep -q '^GYR_LDFLAGS=.*,-framework,CoreMotion' log
	grep -Fq '<key>NSMotionUsageDescription</key><string>Tilt &amp; steer $(GYR_DOLLAR)(PRODUCT_NAME)</string>' Capture.app/Info.plist
	grep -Fq '<key>NSMicrophoneUsageDescription</key><string>Record voice &amp; $(GYR_DOLLAR)(PRODUCT_NAME)</string>' Capture.app/Info.plist
	: >log
	"$gyr" build --target ios-aarch64 --bundle "$root/examples/hud" -o Tilt.app
	grep -qx 'GCC_PREPROCESSOR_DEFINITIONS=GYR_MOTION=1' log
	grep -q '^GYR_LDFLAGS=.*,-framework,CoreMotion' log
	grep -q 'NSMotionUsageDescription' Tilt.app/Info.plist
	! grep -q 'NSMicrophoneUsageDescription' Tilt.app/Info.plist || fail 'unexpected microphone usage'
	: >log
	for cmd in build run package; do
		reject 'dry-run is for flash' "$gyr" "$cmd" Phone --dry-run
		reject 'GYR_IOS_TEAM' "$gyr" "$cmd" Phone --identity 'Example'
	done
	[ ! -s log ] || fail 'ran tools for unsupported signing or dry-run options'
	out='build dir/Example.app'
	"$gyr" build --bundle Phone -o "$out"
	grep -q '^iphonesimulator$' log
	grep -q '^CODE_SIGN_IDENTITY=-$' log
	grep -q '^codesign$' log
	grep -q '^IPHONEOS_DEPLOYMENT_TARGET=17.2$' log
	grep -q '^PRODUCT_BUNDLE_IDENTIFIER=org.example.phone$' log
	! grep -q 'GYR_AUDIO' log || fail 'unexpected audio bridge'
	grep -Fq 'A &amp; B $(GYR_DOLLAR)(PRODUCT_NAME)' "$out/Info.plist"
	grep -q 'GyrSceneDelegate' "$out/Info.plist"
	grep -q 'org.example.phone.note' "$out/Info.plist"
	grep -q 'phone-demo' "$out/Info.plist"
	for orientation in LandscapeLeft Portrait LandscapeRight PortraitUpsideDown; do
		grep -q "UIInterfaceOrientation$orientation</string>" "$out/Info.plist"
	done
	cmp "$out/assets/space dir/data.txt" 'Phone/assets/space dir/data.txt'
	if grep -q '^icon =' Phone/gyr.toml; then cmp Phone/icon.png "$out/Assets.car"; fi
	reject 'refusing to overwrite' "$gyr" build Phone -o "$out"
	ln -s . Phone/assets/loop
	reject 'regular files' "$gyr" build Phone -o Fail.app
	rm Phone/assets/loop
	reject 'inside assets' "$gyr" build Phone -o Phone/assets/Fail.app
	: >log
	"$gyr" build --target ios-aarch64 --release --bundle Phone >report
	grep -q 'unsigned' report
	[ -s 'A & B $(PRODUCT_NAME).app/Gyr' ]
	grep -q '^Release$' log
	grep -q '^iphoneos$' log
	grep -q '^CODE_SIGNING_ALLOWED=NO$' log
	! grep -q '^codesign$' log || fail "unexpected signature"
	: >log
	(cd Phone && "$gyr" package -o ../Unsigned.ipa)
	grep -q '^Release$' log
	grep -q '^ditto$' log
	[ -s Unsigned.ipa ]
	reject 'refusing to overwrite' "$gyr" package Phone -o Unsigned.ipa
	reject 'refusing to overwrite' env COMPETING_OUTPUT=New.ipa "$gyr" package Phone -o New.ipa
	grep -q '^original$' New.ipa
	echo 'ok    bundle, resources, orientations and unsigned packaging'

	: >log
	GYR_IOS_HEADLESS=0 "$gyr" run Phone -- 'one argument' '--flag' '$(touch injected)'
	grep -q '^current$' log
	grep -q '^open$' log
	grep -Fxq "$DEVELOPER_DIR/Applications/Simulator.app" log
	grep -q '^one argument$' log
	grep -q '^--flag$' log
	grep -Fq '$(touch injected)' log
	[ ! -e injected ]
	rmdir "$DEVELOPER_DIR/Applications/Simulator.app"
	mkdir -p "$DEVELOPER_DIR/../Applications/DeviceHub.app"
	: >log
	GYR_IOS_SIMULATOR=new "$gyr" run Phone
	grep -q '/Applications/DeviceHub.app$' log
	grep -Fxq 'devices://device/open?id=new' log
	! grep -q 'CurrentDeviceUDID' log || fail "legacy launch arguments sent to Device Hub"
	: >log
	(cd Phone && "$gyr" run -- 'implicit project' '--literal')
	grep -Fxq 'devices://device/open?id=current' log
	grep -q '^implicit project$' log
	grep -q '^--literal$' log
	: >log
	GYR_IOS_SIMULATOR=new GYR_IOS_HEADLESS=1 "$gyr" run Phone
	grep -q '^new$' log
	! grep -q '^open$' log || fail "unexpected Simulator GUI"
	! grep -q '^xcode-select$' log || fail "unexpected GUI lookup in headless mode"
	reject 'not an available iPhone' env GYR_IOS_SIMULATOR=old "$gyr" run Phone
	reject 'not an available iPhone' env GYR_IOS_SIMULATOR=missing "$gyr" run Phone
	echo '{"devices":{}}' >"$DEVICES"
	reject 'no compatible iPhone' "$gyr" run Phone
	echo '{' >"$DEVICES"
	reject 'invalid simctl' "$gyr" run Phone
	echo 'ok    compatible Simulator selection, headless launch and literal arguments'

	# All device commands below use the stand-ins. A copied project with
	# the same bundle ID must not inherit another directory's settings.
	mkdir -p "$XDG_CONFIG_HOME/gyr"
	localfile=$XDG_CONFIG_HOME/gyr/ios.json
	project=$(cd Phone && pwd -P)
	cp -R Phone Copy
	: >log
	reject 'GYR_IOS_DEVICE' "$gyr" run Phone --target ios-aarch64
	reject 'GYR_IOS_TEAM' env GYR_IOS_DEVICE=test-phone "$gyr" run Phone --target ios-aarch64
	reject 'GYR_IOS_DEVICE' env GYR_IOS_TEAM=A123456789 "$gyr" run Phone --target ios-aarch64
	reject 'GYR_IOS_DEVICE' env GYR_IOS_TEAM=A123456789 GYR_IOS_DEVICE=--help "$gyr" run Phone --target ios-aarch64
	[ ! -s log ] || fail 'used tools without an explicit signing team and device'
	printf '{"%s":{"team":"A123456789","team":"B123456789"}}\n' "$project" >"$localfile"
	reject 'invalid project settings' "$gyr" package Phone -o Bad.ipa
	printf '{"%s":{},"%s":{}}\n' "$project" "$project" >"$localfile"
	reject 'one settings object' "$gyr" package Phone -o Bad.ipa
	printf '{"%s":{"team":"A123456789","device":"test-phone","profile":"Local Profile","identity":"Apple Development"}}\n' "$project" >"$localfile"
	reject 'GYR_IOS_DEVICE' "$gyr" run Copy --target ios-aarch64
	"$gyr" package Copy -o Copy.ipa
	grep -q '^CODE_SIGNING_ALLOWED=NO$' log
	! grep -q '^DEVELOPMENT_TEAM=' log || fail 'another project used private signing settings'
	: >log
	(cd Phone && "$gyr" run --target ios-aarch64 -- '--console' 'two words')
	grep -q '^DEVELOPMENT_TEAM=A123456789$' log
	grep -q '^PROVISIONING_PROFILE_SPECIFIER=Local Profile$' log
	grep -q '^CODE_SIGN_IDENTITY=Apple Development$' log
	[ "$(grep -c '^devicectl$' log)" = 2 ]
	grep -q '^--console$' log
	grep -q '^two words$' log
	! grep -Eq '^(open|simctl)$' log || fail 'device run opened the Simulator'
	: >log
	GYR_IOS_TEAM=B123456789 GYR_IOS_DEVICE=other "$gyr" run Phone --target ios-aarch64
	grep -q '^DEVELOPMENT_TEAM=B123456789$' log
	grep -q '^CODE_SIGN_STYLE=Automatic$' log
	! grep -q 'Local Profile' log || fail 'mixed environment and project signing settings'
	: >log
	reject 'xcrun failed' env FAIL_INSTALL=1 "$gyr" run Phone --target ios-aarch64
	! grep -q '^launch$' log || fail 'launched after a failed install'
	: >log
	reject 'codesign failed' env FAIL=codesign "$gyr" run Phone --target ios-aarch64
	! grep -q '^devicectl$' log || fail 'installed without signature verification'
	printf '{' >"$localfile"
	reject 'ios.json' "$gyr" package Phone -o Bad.ipa
	"$gyr" build Phone -o IgnoreLocal.app
	rm "$localfile"
	echo 'ok    project-scoped device signing, install and launch'

	: >log
	reject 'ten-character' env GYR_IOS_TEAM=bad "$gyr" package Phone
	reject 'set GYR_IOS_TEAM' env GYR_IOS_PROFILE=bad "$gyr" package Phone
	export GYR_IOS_TEAM=A123456789
	reject 'requires GYR_IOS_PROFILE' env GYR_IOS_SIGN_IDENTITY=bad "$gyr" package Phone
	reject 'missing its provisioning profile' env NO_PROFILE=1 "$gyr" package Phone
	"$gyr" package Phone -o Signed.ipa
	grep -q '^DEVELOPMENT_TEAM=A123456789$' log
	grep -q '^CODE_SIGN_STYLE=Automatic$' log
	grep -q '^codesign$' log
	GYR_IOS_PROFILE='Test Profile' GYR_IOS_SIGN_IDENTITY='Apple Distribution' \
		"$gyr" package Phone --target ios-aarch64
	[ -s 'A & B $(PRODUCT_NAME).ipa' ]
	grep -q '^CODE_SIGN_STYLE=Manual$' log
	grep -q '^PROVISIONING_PROFILE_SPECIFIER=Test Profile$' log
	grep -q '^CODE_SIGN_IDENTITY=Apple Distribution$' log
	for cmd in xcodebuild codesign ditto; do
		reject "$cmd failed (exit 9)" env FAIL="$cmd" "$gyr" package Phone -o Fail.ipa
		[ ! -e Fail.ipa ] || fail "published a partial IPA"
	done
	cp Phone/gyr.toml app-config
	for name in libExample.dylib /System/Library/Frameworks/One.framework/Two /usr/lib/libx,-other.dylib; do
		cp app-config Phone/gyr.toml
		printf '\n[c.ios]\nshared = ["%s"]\n' "$name" >>Phone/gyr.toml
		reject 'SDK framework or system library' "$gyr" build Phone -o Fail.app
	done
	cp app-config Phone/gyr.toml
	: >Phone/absolute.ld
	printf '\n[c]\nsymbols = ["absolute.ld"]\n' >>Phone/gyr.toml
	reject 'symbols is for bare-metal' "$gyr" build Phone -o Fail.app
	cp app-config Phone/gyr.toml
	cat >>Phone/gyr.toml <<'TOML'

[c]
objects = ["native input.o"]
archives = ["lib,answer.a"]

[ c.ios ]
shared = ["/System/Library/Frameworks/CoreMedia.framework/CoreMedia", "/usr/lib/libsqlite3.dylib"]

[c.macos]
shared = ["AppKit"]
TOML
	reject "cannot read blob 'native input.o'" "$gyr" build Phone -o Fail.app
	: >'Phone/native input.o'
	: >Phone/lib,answer.a
	"$gyr" build Phone -o Native.app
	grep -q '/Phone/native input.o$' log
	grep -q '/Phone/lib,answer.a$' log
	grep -q '^GYR_LDFLAGS=.*,-framework,CoreMedia,-lsqlite3' log
	! grep -q 'AppKit' log || fail 'unexpected desktop framework'
	[ -z "$(find . -name '.gyr-ios.*' -print)" ] || fail "leaked a staging directory"
	echo 'ok    signing options, signature verification and failure cleanup'
)
if [ "$(uname -s)" = Darwin ] && xcrun --sdk iphonesimulator --show-sdk-path >/dev/null 2>&1 &&
   xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1; then
	bounded 180 "$gyr" build Sound --release --bundle -o Recording.app || exit $?
	[ "$(plutil -extract NSMicrophoneUsageDescription raw Recording.app/Info.plist)" = 'Record voice & $(PRODUCT_NAME)' ]
	[ "$(plutil -extract NSMotionUsageDescription raw Recording.app/Info.plist)" = 'Tilt & steer $(PRODUCT_NAME)' ]
	xcrun otool -L Recording.app/Gyr >libraries
	grep -q 'AudioToolbox.framework/AudioToolbox' libraries
	grep -q 'AVFAudio.framework/AVFAudio' libraries
	# The mock run pinned two empty files. Replace them with real native
	# inputs and let this temporary project record their hashes afresh.
	rm -f Phone/gyr.lock
	cat >Phone/src/main.gyr <<'GYR'
extern "C" fn native_value() -> i32
pub extern "C" fn mobile_callback(x: i32) -> i32 { x +% 1 }
async fn main() { assert(native_value() == 42) }
GYR
	cat >native.m <<'OBJC'
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#include <sqlite3.h>
extern int answer(void);
extern int mobile_callback(int);
int native_value(void)
{
	if (!sqlite3_libversion_number() || CMTimeGetSeconds(CMTimeMake(1, 1)) != 1.0)
		return 0;
	return mobile_callback(answer()) + (int)[@"gyr" length];
}
OBJC
	echo 'int answer(void) { return 38; }' >answer.c
	xcrun --sdk iphonesimulator clang -target arm64-apple-ios17.2-simulator -c native.m -o 'Phone/native input.o'
	xcrun --sdk iphonesimulator clang -target arm64-apple-ios17.2-simulator -c answer.c -o answer.o
	xcrun libtool -static answer.o -o Phone/lib,answer.a
	bounded 180 "$gyr" build --bundle Phone -o 'build dir/Real.app' || exit $?
	out='build dir/Real.app'
	codesign --verify --strict "$out"
	xcrun vtool -show-build "$out/Gyr" >commands
	grep -q 'platform IOSSIMULATOR' commands
	grep -q 'minos 17.2' commands
	xcrun otool -l "$out/Gyr" | grep -q 'stacksize 8388608'
	xcrun otool -L "$out/Gyr" >libraries
	grep -q 'CoreMedia.framework/CoreMedia' libraries
	grep -q '/libsqlite3' libraries
	[ "$(plutil -extract CFBundleDisplayName raw "$out/Info.plist")" = 'A & B $(PRODUCT_NAME)' ]
	[ "$(plutil -extract UISupportedInterfaceOrientations.0 raw "$out/Info.plist")" = UIInterfaceOrientationLandscapeLeft ]
	cmp "$out/assets/space dir/data.txt" 'Phone/assets/space dir/data.txt'
	if grep -q '^icon =' Phone/gyr.toml; then
		[ -s "$out/Assets.car" ]
		[ "$(plutil -extract CFBundleIcons.CFBundlePrimaryIcon.CFBundleIconName raw "$out/Info.plist")" = AppIcon ]
	fi
	bounded 180 "$gyr" package Mobile_Example --target ios-aarch64 -o Device.ipa || exit $?
	unzip -q Device.ipa
	xcrun vtool -show-build Payload/Gyr.app/Gyr >commands
	grep -q 'platform IOS$' commands
	grep -q 'minos 17.0' commands
	xcrun otool -l Payload/Gyr.app/Gyr | grep -q 'stacksize 8388608'
	[ "$(plutil -extract CFBundleIdentifier raw Payload/Gyr.app/Info.plist)" = com.example.MobileExample ]
	echo 'ok    Xcode linked a signed simulator app with native inputs and an unsigned device IPA'
fi
if [ "${GYR_IOS_SMOKE:-0}" = 1 ]; then
	sh "$root/test/ios/simulator.sh" "$gyr" "$root"
fi
