#!/bin/sh
# Apple tool stand-ins for the portable driver tests. Check the stage and
# record argv one entry per line so argument splitting is observable.
set -eu
name=${0##*/}
printf '%s\n' "$name" "$@" >>"$LOG"
[ "${FAIL:-}" != "$name" ] || exit 9
case $name in
xcodebuild)
	[ "$1" = -quiet ]
	[ "$2" = -project ]
	[ "$5" = Gyr ]
	work=${3%/*}
	[ -s "$3/project.pbxproj" ]
	[ -s "$work/main.m" ]
	[ -s "$work/audio.m" ]
	[ -s "$work/mobile.m" ]
	[ -s "$work/bridge.h" ]
	[ -s "$work/Gyr.o" ]
	[ -s "$work/Info.plist" ]
	[ -d "$work/assets" ]
	out=$work/products/Gyr.app
	mkdir -p "$out"
	cp "$work/Gyr.o" "$out/Gyr"
	cp "$work/Info.plist" "$out/"
	cp -R "$work/assets" "$out/"
	for arg do
		case $arg in
		DEVELOPMENT_TEAM=*) [ "${NO_PROFILE:-}" ] || echo profile >"$out/embedded.mobileprovision" ;;
		GYR_LDFLAGS=*,-filelist,NativeInputs*)
			[ -s "$work/NativeInputs" ]
			while IFS= read -r path; do [ -f "$path" ]; done <"$work/NativeInputs"
			cat "$work/NativeInputs" >>"$LOG" ;;
		ASSETCATALOG_COMPILER_APPICON_NAME=AppIcon)
			icons=$work/App.xcassets/AppIcon.appiconset
			grep -q 'AppIcon.png' "$icons/Contents.json"
			cp "$icons/AppIcon.png" "$out/Assets.car" ;;
		esac
	done ;;
codesign)
	[ "$1" = --verify ]
	[ "$2" = --strict ]
	[ -s "$3/Gyr" ] ;;
ditto)
	[ "$4" = --keepParent ]
	[ "${5##*/}" = Payload ]
	[ -s "$5/Gyr.app/Gyr" ]
	if [ "${COMPETING_OUTPUT:-}" ]; then echo original >"$COMPETING_OUTPUT"; fi
	cp "$5/Gyr.app/Info.plist" "$6" ;;
xcrun)
	if [ "$1" = devicectl ]; then
		[ "$2" = device ]
		[ "$5" = --device ]
		[ "$6" = "${GYR_IOS_DEVICE:-test-phone}" ]
		case "$3 $4" in
		'install app')
			[ -s "$7/embedded.mobileprovision" ]
			[ -s "$7/Gyr" ]
			[ -z "${FAIL_INSTALL:-}" ] || exit 9 ;;
		'process launch')
			[ "$7" = --terminate-existing ]
			[ "$8" = org.example.phone ]
			[ "$#" = 8 ] || [ "$9" = -- ] ;;
		*) exit 7 ;;
		esac
		exit 0
	fi
	[ "$1" = simctl ]
	case $2 in
	list)
		[ "$3" = -j ]
		[ "$5" = devices ]
		[ "$6" = available ]
		cp "$DEVICES" "${4#--json-output=}" ;;
	bootstatus) [ "$4" = -b ] ;;
	install) [ -s "$4/Gyr" ] ;;
	launch) [ "$3" = --terminate-running-process ] ;;
	*) exit 7 ;;
	esac ;;
xcode-select)
	[ "$1" = --print-path ]
	printf '%s\n' "$DEVELOPER_DIR" ;;
open)
	[ "$1" = -a ]
	case $2 in
	*/DeviceHub.app)
		[ -d "$2" ]
		[ "$3" = "devices://device/open?id=${GYR_IOS_SIMULATOR:-current}" ] ;;
	Simulator|*/Simulator.app)
		[ "$2" = Simulator ] || [ -d "$2" ]
		[ "$3" = --args ]
		[ "$4" = -CurrentDeviceUDID ]
		[ "$5" = "${GYR_IOS_SIMULATOR:-current}" ] ;;
	*) exit 7 ;;
	esac ;;
*) exit 8 ;;
esac
