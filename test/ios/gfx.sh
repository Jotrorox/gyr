#!/bin/sh
# Cross-compile the gfx probe without Xcode. With "live", use the
# disposable iPhone already booted by simulator.sh.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ios-gfx.XXXXXX")
id=org.gyr.Glyph${tmp##*.}
installed=
cleanup() {
	if [ -n "$installed" ]; then
		bounded 30 xcrun simctl uninstall "$GYR_IOS_SIMULATOR" "$id" || :
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
export GYR_STD="$root/std" GYR_LIB="$root/lib"
mkdir "$tmp/src"
cp "$root/test/ios/gfx.gyr.in" "$tmp/src/main.gyr"
cat >"$tmp/gyr.toml" <<TOML
[app]
name = "Glyph"
identifier = "$id"
[deps]
gfx = { lib = "gfx" }
TOML

if [ "${3:-}" != live ]; then
	for target in ios-aarch64 ios-sim-aarch64; do
		"$gyr" size --target "$target" --release --verify "$tmp" >"$tmp/size"
		for symbol in CTFontCreateUIFontForLanguage MTLCreateSystemDefaultDevice gyr_ios_open; do
			grep -q "^imports: .*_$symbol" "$tmp/size" || { echo "$target: missing $symbol" >&2; exit 1; }
		done
	done
	echo 'ok    iOS gfx, Core Text and Metal imports on device and Simulator'
	exit 0
fi

: "${GYR_IOS_SIMULATOR:?live gfx test needs a simulator UDID}"
export GYR_IOS_HEADLESS=1
bounded 240 "$gyr" run --target ios-sim-aarch64 --release "$tmp" || exit $?
installed=1
bounded 30 xcrun simctl get_app_container "$GYR_IOS_SIMULATOR" "$id" data >"$tmp/container" || exit $?
marker=$(cat "$tmp/container")/Documents/glyph
i=0
while ! grep -qx ok "$marker" 2>/dev/null; do
	if [ "$i" -ge 45 ]; then
		echo "iOS gfx: no successful Metal readback and presentation in $marker" >&2
		cat "$marker" >&2 || :
		exit 1
	fi
	i=$((i + 1))
	sleep 1
done
echo 'ok    iOS system font, Metal glyph readback and window presentation'
