#!/bin/sh
# Exercise APK creation, failure cleanup, launch and key selection on POSIX.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-android.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export GYR_STD="$root/std" HOME="$tmp/home" TMPDIR="$tmp/temp dir" LOG="$tmp/args"
export ANDROID_HOME="$tmp/Android SDK" JAVA_HOME="$tmp/JDK" PATH="$tmp/bin:$PATH"
unset ANDROID_SERIAL ANDROID_NDK_HOME ANDROID_NDK_ROOT GYR_ANDROID_KEYSTORE GYR_ANDROID_KEY_ALIAS
unset GYR_ANDROID_KEY_PASS GYR_ANDROID_STORE_PASS
unset GYR_ANDROID_BUNDLETOOL
export ANDROID_AVD_HOME="$tmp/virtual devices" GYR_CACHE="$tmp/cache"
mkdir "$HOME" "$TMPDIR" "$ANDROID_AVD_HOME"
printf 'phone-1\tdevice\n' >args.devices
: >args.sha
reject() {
	message=$1
	shift
	if "$@" >error 2>&1; then echo "unexpected success: $*" >&2; exit 1; fi
	grep -Fq -- "$message" error || { cat error; exit 1; }
	[ -z "$(find . -name '.gyr-android.*' -print)" ]
}

"$gyr" new Phone --target android
echo 'pub extern "C" fn gyr_frame() {}' >Phone/src/main.gyr
mkdir -p Phone/assets
echo asset >Phone/assets/one.txt
reject ANDROID_HOME "$gyr" build Phone

case $(uname -s) in Darwin) host=darwin-x86_64 ;; *) host=linux-x86_64 ;; esac
tools="$ANDROID_HOME/build-tools/36.0.0"
ndk="$ANDROID_HOME/ndk/28.1/toolchains/llvm/prebuilt/$host"
for file in "$tools/d8" "$JAVA_HOME/bin/java" "$JAVA_HOME/bin/javac" "$JAVA_HOME/bin/jar" \
	"$ANDROID_HOME/emulator/emulator" "$tools/aapt2" "$tools/zipalign" "$tools/apksigner" "$ndk/bin/clang" \
	"$ANDROID_HOME/platform-tools/adb" "$JAVA_HOME/bin/keytool" "$tmp/bin/zip" "$tmp/bin/unzip" \
	"$ndk/bin/llvm-strip" "$tmp/bin/bundletool" "$JAVA_HOME/bin/jarsigner"; do
	mkdir -p "${file%/*}"
	cp "$root/test/android/tool.sh" "$file"
	chmod +x "$file"
done
for ver in 9 36.1 37-preview; do
	mkdir -p "$ANDROID_HOME/platforms/android-$ver"
	touch "$ANDROID_HOME/platforms/android-$ver/android.jar"
done
sh "$root/test/mobile/project.sh" "$gyr" "$root" "$tmp"
"$gyr" android doctor >doctor
grep -q 'Ready to build ARM64' doctor
mv "$tools" "$ANDROID_HOME/build-tools/34.0.0"
reject 'Build Tools 35' "$gyr" android doctor
mv "$ANDROID_HOME/build-tools/34.0.0" "$tools"
mv "$ANDROID_HOME/platforms/android-36.1" "$ANDROID_HOME/platforms/android-32"
reject 'platforms;android-33' "$gyr" android doctor
mv "$ANDROID_HOME/platforms/android-32" "$ANDROID_HOME/platforms/android-36.1"
mv "$tools/d8" "$tools/missing"
reject 'missing d8' "$gyr" android doctor
mv "$tools/missing" "$tools/d8"
reject 'usage: gyr android' "$gyr" android wrong
(cd Phone && "$gyr" package)
grep -q signed Phone/Phone.apk
grep -q '^--target=aarch64-linux-android28$' args
grep -q 'android-36.1/android.jar' args
grep -q 'targetSdkVersion="36"' args.xml
if grep -q INTERNET args.xml; then exit 1; fi
grep -q 'org.gyr.GyrActivity' args.xml
grep -q '^d8$' args
grep -q '^keytool$' args
reject 'package --release needs a signing key' "$gyr" package Phone --release -o release.apk
reject 'package --release needs a signing key' "$gyr" package Phone --release -O2 -o release.apk
reject 'package --release needs a signing key' "$gyr" package Phone --format aab --release
reject 'conflicts with APK' "$gyr" package Phone -o wrong.aab
reject 'conflicts with AAB' "$gyr" package Phone --format aab -o wrong.apk
reject GYR_ANDROID_BUNDLETOOL env GYR_ANDROID_BUNDLETOOL=missing "$gyr" package Phone --format aab
reject 'outside the app' env GYR_ANDROID_KEYSTORE=Phone/assets/one.txt "$gyr" package Phone -o accidental.apk
: >args
"$gyr" package Phone -o repeat.apk >warm
grep -q 'reusing unchanged' warm
[ ! -s args ]
cmp Phone/Phone.apk repeat.apk
reject 'gyr android doctor' env FAIL_TOOL=javac "$gyr" package Phone --no-cache -o uncached.apk
: >args
echo 'another asset' >Phone/assets/one.txt
"$gyr" package Phone -o changed.apk
grep -q '^clang$' args
if grep -q '^d8$' args; then exit 1; fi
reject 'refusing to overwrite' "$gyr" package Phone -o Phone/Phone.apk
grep -q signed Phone/Phone.apk

sed -e 's/min_sdk = 28/min_sdk = 30/' -e 's/version_code = 1/version_code = 8/' \
	-e 's/name = "Phone"/name = "A \& B"/' Phone/gyr.toml >manifest
mv manifest Phone/gyr.toml
cat >>Phone/gyr.toml <<'TOML'
internet = true
permissions = ["CAMERA", "VIBRATE"]
target_sdk = 35
[c.android]
shared = ["z"]
[c.linux]
shared = ["no_such_library"]
TOML
: >args
"$gyr" build Phone -o "App with spaces.apk"
grep -q '^--target=aarch64-linux-android30$' args
bounded 40 env TEST_ABI=x86_64 "$gyr" run Phone --target android-x86_64 || exit $?
grep -q '^--target=x86_64-linux-android30$' args
reject 'needs authorization, x86_64' "$gyr" run Phone --target android-x86_64 --device phone-1
grep -q '^-l:libz.so$' args
grep -q 'android:label="A &amp; B"' args.xml
grep -q 'versionCode="8"' args.xml
grep -q 'targetSdkVersion="35"' args.xml
grep -q 'android.permission.INTERNET' args.xml
grep -q 'android.permission.CAMERA' args.xml
grep -q 'android.permission.VIBRATE' args.xml
bounded 40 "$gyr" run Phone || exit $?
grep -q '^install$' args
grep -q '^com.example.Phone/org.gyr.GyrActivity$' args
[ "$(cat args.installed)" = phone-1 ]
printf 'phone-2\tdevice\n' >>args.devices
reject 'multiple compatible' "$gyr" run Phone
reject 'no connected device' "$gyr" run Phone --device nonexistent
# The signed APK produced by the double is always the seven bytes "signed\n".
echo 'ad093de033f89b590459503f94d25ea4a36fd044f7ce6d674f43e0d8412161f9  base.apk' >args.sha
bounded 40 "$gyr" run Phone --device phone-2 --logs >follow 2>&1 || { cat follow; exit 1; }
grep -q 'application log line' follow
grep -q 'skipping install' follow
grep -q '^--uid=12345$' args
[ "$(cat args.started)" = phone-2 ]
for name in Old Fast X86; do
	dir=$ANDROID_AVD_HOME/$name.avd
	mkdir "$dir"
	api=36
	abi=arm64-v8a
	case $name in Old) api=29 ;; X86) abi=x86_64 ;; esac
	printf 'target=android-%s\npath=%s\n' "$api" "$dir" >"$ANDROID_AVD_HOME/$name.ini"
	echo "abi.type=$abi" >"$dir/config.ini"
done
: >args.devices
"$gyr" android devices >list
grep -q 'avd:Fast  API 36  arm64-v8a' list
reject 'no compatible' "$gyr" run Phone --device avd:X86
bounded 40 "$gyr" run Phone || exit $?
[ "$(cat args.booted)" = Fast ]
[ "$(cat args.started)" = emulator-5562 ]
bounded 40 "$gyr" run Phone --device avd:Fast || exit $?
if grep -q '^keytool$' args; then exit 1; fi
reject 'does not yet support app arguments' "$gyr" run Phone -- extra
ln -s ../gyr.toml Phone/assets/link
reject 'only regular files' "$gyr" package Phone -o failed.apk
rm Phone/assets/link
export GYR_ANDROID_KEYSTORE="$tmp/signing key"
echo test >"$GYR_ANDROID_KEYSTORE"
reject GYR_ANDROID_KEY_ALIAS "$gyr" package Phone -o failed.apk
export GYR_ANDROID_KEY_ALIAS=example GYR_ANDROID_STORE_PASS=test-store GYR_ANDROID_KEY_PASS=test-key
reject 'failed (exit 17)' env FAIL_TOOL=apksigner "$gyr" package Phone -o failed.apk
[ ! -e failed.apk ]
"$gyr" package Phone --target android-aarch64 -o custom.apk
grep -q signed custom.apk
grep -q '^env:GYR_ANDROID_STORE_PASS$' args
grep -q '^env:GYR_ANDROID_KEY_PASS$' args
unset GYR_ANDROID_KEYSTORE GYR_ANDROID_KEY_ALIAS
sed '/^\[android\]/a\
release_keystore = "../signing key"\
release_key_alias = "upload"\
abis = ["arm64-v8a", "x86_64"]\
splash_background = "#2368AD"
' Phone/gyr.toml >manifest
mv manifest Phone/gyr.toml
: >args
reject 'failed (exit 17)' env FAIL_TOOL=bundletool "$gyr" package Phone --release --format aab
reject 'failed (exit 17)' env FAIL_TOOL=jarsigner "$gyr" package Phone --release --format aab
[ ! -e 'A & B.aab' ] && [ ! -e 'A & B.aab.symbols.zip' ]
"$gyr" package Phone --release --format=aab
grep -q signed 'A & B.aab'
grep -q symbols 'A & B.aab.symbols.zip'
grep -q '#2368AD' args.colors
grep -q '^--proto-format$' args
grep -q '^--metadata-file=.*x86_64/libgyr.so.dbg:' args
grep -q '^-storepass:env$' args
grep -q '^GYR_ANDROID_KEY_PASS$' args
grep -q '^upload$' args
grep -q '^validate$' args
echo existing >release.apk.symbols.zip
reject 'cannot publish' "$gyr" package Phone --release --format apk -o release.apk
[ ! -e release.apk ]
grep -q existing release.apk.symbols.zip
"$gyr" package Phone --release --format apk -o store.apk
grep -q signed store.apk
grep -q symbols store.apk.symbols.zip
grep -q '^lib/x86_64/libgyr.so$' args
mkdir -p Phone/native/arm64-v8a Phone/native/x86_64
touch Phone/native/arm64-v8a/util.o Phone/native/x86_64/util.o
printf '\n[c]\nobjects = ["native/{abi}/util.o"]\n' >>Phone/gyr.toml
"$gyr" package Phone --format apk -o prebuilt.apk
grep -q '/native/arm64-v8a/util.o$' args
grep -q '/native/x86_64/util.o$' args
grep -q 'path = "native/arm64-v8a/util.o"' Phone/gyr.lock
grep -q 'path = "native/x86_64/util.o"' Phone/gyr.lock
cp Phone/gyr.lock prebuilt.lock
echo changed >Phone/native/x86_64/util.o
reject 'gyr.lock records' "$gyr" package Phone -o replaced.apk
cmp Phone/gyr.lock prebuilt.lock
if grep -Eq 'test-store|test-key' args; then exit 1; fi
echo 'ok    Android SDK selection, APK and AAB resources, signing, symbols, install and cleanup'
