#!/bin/sh
# Fake SDK tools that check the staged files, even for paths containing spaces.
set -eu
name=${0##*/}
printf '%s\n' "$name" "$@" >>"$LOG"
[ "${FAIL_TOOL:-}" != "$name" ] || exit 17
option() {
	key=$1
	shift
	while [ "$1" != "$key" ]; do shift; done
	printf '%s\n' "$2"
}
case $name in
java|javac) : ;;
jar) echo jar >"$2" ;;
d8) echo dex >"$(option --output "$@")/classes.dex" ;;
emulator)
	case $1 in
	-list-avds) printf 'Old\nFast\nX86\n' ;;
	-avd) echo "$2" >"$LOG.booted" ;;
	esac ;;
clang)
	out=$(option -o "$@")
	for arg do
		case $arg in
		*/Gyr*.o) object=$arg ;;
		esac
	done
	[ -s "$object" ]
	machine=$(od -An -tu1 -j18 -N1 "$object" | tr -d ' ')
	case $1 in
	--target=x86_64-*) [ "$machine" = 62 ] ;;
	--target=aarch64-*) [ "$machine" = 183 ] ;;
	*) exit 7 ;;
	esac
	echo so >"$out" ;;
llvm-strip)
	grep -q so "$4"
	echo stripped-so >"$(option -o "$@")" ;;
aapt2)
	if [ "$1" = compile ]; then
		res=$(option --dir "$@")
		grep -q 'windowSplashScreenBackground' "$res/values-v31/launch.xml"
		cp "$res/values/colors.xml" "$LOG.colors"
		echo res >"$(option -o "$@")"
		exit 0
	fi
	[ "$1" = link ]
	cp "$(option --manifest "$@")" "$LOG.xml"
	grep -q asset "$(option -A "$@")/one.txt"
	echo apk >"$(option -o "$@")" ;;
zip)
	if [ "$2" = -r ]; then
		grep -q so arm64-v8a/libgyr.so
		echo symbols >"$3"
	elif [ "$3" = -r ]; then
		grep -q dex dex/classes.dex
		grep -q manifest manifest/AndroidManifest.xml
		grep -q stripped-so lib/arm64-v8a/libgyr.so
		grep -q stripped-so lib/x86_64/libgyr.so
		echo module >"$4"
	else
		[ "$2" = -0 ] && [ -f "$4" ] || exit 1
		for last do :; done
		grep -q dex "$last"
		cat "$4" >>"$3"
	fi ;;
unzip)
	grep -q apk "$2"
	echo manifest >"$4/AndroidManifest.xml"
	echo resources >"$4/resources.pb" ;;
bundletool)
	case $1 in
	build-bundle)
		grep -q PAGE_ALIGNMENT_16K BundleConfig.json
		grep -q module base.zip
		echo aab >unsigned.aab ;;
	validate) grep -q signed signed.aab ;;
	esac ;;
jarsigner)
	if [ "$1" = -verify ]; then
		[ "$2" = -strict ]
		grep -q signed "$7"
	else
		grep -q aab "$9"
		echo signed >"$(option -signedjar "$@")"
	fi ;;
zipalign)
	[ "$1" = -P ] && [ "$2" = 16 ] && [ "$3" = 4 ] || exit 1
	grep -q so "$4"
	cp "$4" "$5" ;;
keytool)
	echo debug >"$(option -keystore "$@")" ;;
apksigner)
	case $1 in
	sign)
		[ -s "$(option --ks "$@")" ]
		for last do :; done
		grep -q apk "$last"
		echo signed >"$(option --out "$@")" ;;
	verify) grep -q signed "$2" ;;
	esac ;;
adb)
	if [ "$1" = devices ]; then
		if [ -f "$LOG.booted" ]; then
			printf 'emulator-5562\tdevice\n'
		else
			cat "$LOG.devices"
		fi
		exit 0
	fi
	[ "$1" = -s ]
	serial=$2
	shift 2
	case "$*" in
	'shell getprop ro.product.cpu.abilist') echo "${TEST_ABI:-arm64-v8a,armeabi-v7a}" ;;
	'shell getprop ro.build.version.sdk') echo 36 ;;
	'shell getprop sys.boot_completed') echo 1 ;;
	'emu avd name') cat "$LOG.booted"; echo OK ;;
	'shell pm path '*) echo 'package:/data/app/abc/base.apk' ;;
	'shell sha256sum '*) cat "$LOG.sha" ;;
	'shell pm list packages '*) echo 'package:com.example.Phone uid:12345' ;;
	'shell date '*) echo '1798829000.123' ;;
	install*) grep -q signed "$4"; echo "$serial" >"$LOG.installed" ;;
	'shell am start '*) echo "$serial" >"$LOG.started" ;;
	logcat*) echo 'application log line' ;;
	*) exit 7 ;;
	esac ;;
*) exit 1 ;;
esac
