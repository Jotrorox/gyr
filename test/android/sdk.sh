#!/bin/sh
# Opt in to the installed SDK. Only launch on an explicitly selected emulator.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-android-sdk.XXXXXX")
cd "$tmp"
export GYR_STD="$root/std" GYR_LIB="$root/lib"
unset GYR_ANDROID_KEYSTORE GYR_ANDROID_KEY_ALIAS GYR_ANDROID_STORE_PASS GYR_ANDROID_KEY_PASS
name=GyrSmoke$$
id=com.example.$name
installed=
follower=
cleanup() {
	if [ -n "$follower" ]; then
		kill -INT "$follower" 2>/dev/null || :
		reap "$follower" 5 || :
	fi
	if [ -n "$installed" ]; then bounded 20 "$adb" uninstall "$id" || :; fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
"$gyr" new "$name" --target android
# Reuse the iOS icon to exercise AAPT2 and a shared [app] table.
mkdir -p Image/src
# A small palette makes img.png select indexed color for the splash.
sed '/file.write_all("icon.png"/a\
    for i in 0..256 {\
        RGBA[i * 4] = if i % 16 < 8 { 200 } else { 40 }\
    }\
    var indexed: [u8; >..] = []\
    png.encode(\&mut Z, 16, 16, \&RGBA[0..1024], \&mut indexed, 6).unwrap()\
    file.write_all("splash.png", \&indexed).unwrap()
' "$root/test/ios/icon.gyr.in" >Image/src/main.gyr
printf '[target]\nhost = "native"\n[deps]\nimg = { lib = "img" }\n' >Image/gyr.toml
bounded 120 "$gyr" run --release Image || exit $?
[ "$(od -An -tu1 -j25 -N1 splash.png | tr -d ' ')" = 3 ]
mv icon.png splash.png "$name/"
cd "$name"
sed '/^version =/a\
icon = "icon.png"
' gyr.toml >with-icon
mv with-icon gyr.toml
cat >>gyr.toml <<'TOML'
permissions = ["VIBRATE"]
icon_background = "#185942"
splash_background = "#F5FAF8"
splash_icon = "splash.png"
TOML
mkdir assets
printf hello >assets/message.txt
# Exercise a real NDK link and log a marker after presenting the first frame,
# a frame after touch and a frame after regaining focus. Some Android Vulkan
# surfaces support only VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR (8).
cp "$root/test/android/assets.gyr.in" src/assets.gyr
cp "$root/test/android/services.gyr.in" src/services.gyr
sed -e '1i\
use os.stdio
' -e '/^async fn main() {/a\
    check_assets()\
    var first = true\
    var tapped = false\
    var resumed = false
' -e '/^ *win.set_status_bar/a\
    check_services(&w)
' -e '/^ *x = ((px /a\
                    tapped = true
' -e '/^ *Event.Close |/i\
                Event.KeyDown { key: win.Key.Escape, .. } => stdio.out("back pressed"),\
                Event.Text(_) => stdio.out("text received"),\
                Event.Focus(true) => { if !first { resumed = true } }
' -e '/^ *await dev.present()/a\
        if first { first = false; stdio.out("first frame") }\
        if tapped { tapped = false; stdio.out("tap frame") }\
        if resumed { resumed = false; stdio.out("resume frame") }
' src/main.gyr >modified
mv modified src/main.gyr
bounded 120 "$gyr" package || exit $?
unzip -l "$name.apk" >contents
grep -q lib/arm64-v8a/libgyr.so contents
grep -q classes.dex contents
grep -q assets/message.txt contents
grep -q res/drawable/icon.png contents
grep -q 'res/mipmap-.*launcher.xml' contents
grep -q res/drawable/launch.xml contents
grep -q res/drawable/splash_icon.png contents
# Independent test key, never the developer's upload certificate. Keep
# the project used for the live smoke test on its usual debug signature.
(
	mkdir -p ../Store/src
	cp gyr.toml ../Store/
	cp icon.png splash.png ../Store/
	cp -R assets ../Store/
	cd ../Store
	echo 'pub extern "C" fn gyr_frame() {}' >src/main.gyr
	cat >>gyr.toml <<'TOML'
abis = ["arm64-v8a", "x86_64"]
release_keystore = "../test store.p12"
release_key_alias = "upload"
TOML
	export GYR_ANDROID_STORE_PASS=temporary-test-store
	bounded 60 "${JAVA_HOME:+$JAVA_HOME/bin/}keytool" -genkeypair -keystore "../test store.p12" \
		-storepass:env GYR_ANDROID_STORE_PASS -alias upload -keyalg RSA -keysize 2048 -validity 3650 \
		-dname "CN=Gyr Packaging Test" -noprompt || exit $?
	bounded 120 "$gyr" package --release --format apk -o store.apk || exit $?
	unzip -Z1 store.apk >contents
	unzip -Z1 store.apk.symbols.zip >symbols
	for abi in arm64-v8a x86_64; do
		grep -Fxq "lib/$abi/libgyr.so" contents
		grep -Fxq "$abi/libgyr.so" symbols
	done
	if [ -n "${GYR_ANDROID_BUNDLETOOL:-}" ] || command -v bundletool >/dev/null 2>&1; then
		bounded 120 "$gyr" package --release --format aab -o store.aab || exit $?
		unzip -Z1 store.aab >bundle
		grep -Fxq base/manifest/AndroidManifest.xml bundle
		grep -Fxq base/dex/classes.dex bundle
		grep -Fxq base/assets/message.txt bundle
		for abi in arm64-v8a x86_64; do
			grep -Fxq "base/lib/$abi/libgyr.so" bundle
			grep -Fxq "BUNDLE-METADATA/com.android.tools.build.debugsymbols/$abi/libgyr.so.dbg" bundle
		done
	fi
)
[ "${GYR_ANDROID_SMOKE:-}" = 1 ] || exit 0
case ${ANDROID_SERIAL:-} in
emulator-*) ;;
*) echo 'Set ANDROID_SERIAL to a running ARM64 emulator for the Android smoke test' >&2; exit 1 ;;
esac
adb=$ANDROID_HOME/platform-tools/adb
device() { bounded 30 "$adb" "$@" || exit $?; }
installed=yes
bounded 120 "$gyr" run || exit $?
pid=$(device shell pidof "$id")
[ -n "$pid" ]
await_log() {
	i=0
	while [ "$i" -lt 20 ]; do
		device logcat -d --pid="$pid" -s Gyr >log
		if grep -q "$1" log; then return; fi
		sleep 1
		i=$((i + 1))
	done
	cat log >&2
	echo "missing $1 for $id" >&2
	exit 1
}
await_log 'first frame'
await_log 'services ready'
device shell input text hello
await_log 'text received'
# The first Back can dismiss the IME. Subsequent Back must reach the app.
device shell input keyevent BACK
sleep 1
device shell input keyevent BACK
await_log 'back pressed'
device shell input tap 200 300
await_log 'tap frame'
device shell input keyevent HOME
sleep 1
device shell am start -W -n "$id/org.gyr.GyrActivity"
await_log 'resume frame'
[ "$(device shell pidof "$id")" = "$pid" ]
# Let Android save the activity, then reclaim only our background process.
# am kill is a no-op until the process is eligible. A force-stop would
# also discard the task and its saved instance state.
device shell input keyevent HOME
i=0
while [ "$i" -lt 15 ] && [ "$(device shell pidof "$id" || :)" = "$pid" ]; do
	sleep 1
	device shell am kill "$id"
	i=$((i + 1))
done
old_pid=$pid
device shell am start -W -n "$id/org.gyr.GyrActivity"
pid=$(device shell pidof "$id")
[ -n "$pid" ] && [ "$pid" != "$old_pid" ]
await_log 'restored snapshot'
await_log 'first frame'

# The same temporary app, now with lib/gui. Read actual widget positions
# from layout so this works with different densities and aspect ratios.
printf '\n[deps]\ngui = { lib = "gui" }\naudio = { lib = "audio" }\n' >>gyr.toml
cp "$root/test/mobile/drain.gyr.in" src/drain.gyr
cp "$root/test/android/gui.gyr.in" src/main.gyr
bounded 120 "$gyr" run || exit $?
pid=$(device shell pidof "$id")
await_log 'mixer ready'
await_log 'gui bounds'
set -- $(awk '/gui bounds/ {x=$(NF-3); y=$(NF-2); last=$(NF-1); field=$NF} END {print x,y,last,field}' log)
[ "$#" -eq 4 ]
device shell input tap "$1" "$2"
await_log 'gui checked'
device shell input swipe "$1" "$3" "$1" "$2" 350
await_log 'gui scrolled'
device shell input tap "$1" "$4"
await_log 'gui focused'
device shell input text trail
await_log 'gui typed'

# The app exits on its very first frame. Log collection must still see
# the native trap and resolve its offset with the image built for this run.
cat >src/main.gyr <<'GYR'
use os.clock

async fn main() {
    assert(clock.monotonic_us() == 0)
}
GYR
"$gyr" run --logs >follow 2>&1 &
follower=$!
i=0
while [ "$i" -lt 60 ] && kill -0 "$follower" 2>/dev/null; do
	if grep -q 'gyr: trap:' follow; then break; fi
	sleep 1
	i=$((i + 1))
done
grep -Eq 'gyr: trap: assert at .*main.gyr:4:5' follow || { cat follow >&2; exit 1; }
kill -INT "$follower"
reap "$follower" 5 || exit $?
follower=
echo 'ok    Android APK, assets, Vulkan, bridge, text, Back, touch, resume, saved state, GUI and trap locations'
