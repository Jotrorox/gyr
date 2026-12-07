#!/bin/sh
# macapp.sh: wrap a macOS binary built by `gyr build` in a NAME.app bundle,
# so that a program can be shipped (or double-clicked) as a standalone
# application: a Dock icon, a name in the menu bar, and a Resources
# directory beside it. It writes the bundle's Info.plist, copies the
# binary into Contents/MacOS and what it is given into Contents/Resources,
# and signs the bundle ad hoc (a Mach-O needs a signature on Apple
# silicon; `gyr build` already signs the binary, and this signs the bundle
# around it).
#
#     sh tools/macapp.sh [options] BINARY
#
#       -n NAME       the app's name: NAME.app, and what the menu bar
#                     shows (default: the binary's own name)
#       -i ID         the bundle identifier (default: com.example.NAME)
#       -v VERSION    the version the user sees (default: 1.0)
#       -b BUILD      the build number (default: 1)
#       -m MIN        LSMinimumSystemVersion (default: 11.0)
#       -I FILE.icns  an icon, copied into Contents/Resources
#       -R DIR        a directory whose contents are copied into
#                     Contents/Resources (given more than once)
#       -o DIR        where NAME.app is written (default: beside BINARY)
#       -N            do not sign the bundle
#       -h            this text
#
# What a Gyr program's bundle needs is only this: std.win opens its
# windows through AppKit, which reads the bundle for the app's name, its
# icon and its high-resolution setting. A binary that links a dylib
# outside the system (a Homebrew Vulkan loader, say) is not copied: put
# it in a Frameworks directory and name it in the binary's run path, or
# ship it beside the bundle.
set -eu

usage() {
	sed -n '2,/^set -eu$/p' "$0" | sed 's/^# \{0,1\}//; $d'
}

die() {
	echo "macapp: $*" >&2
	exit 1
}

# A value that goes into the plist: no markup and no line break in it.
plain() {
	case "$1" in
	*'<'* | *'>'* | *'&'* | *'
'*) die "\"$1\" is not a plain value (no < > & or line breaks)" ;;
	esac
}

name=
id=
version=1.0
build=1
min=11.0
icon=
out=
sign=1
resources=

while getopts n:i:v:b:m:I:R:o:Nh opt; do
	case $opt in
	n) name=$OPTARG ;;
	i) id=$OPTARG ;;
	v) version=$OPTARG ;;
	b) build=$OPTARG ;;
	m) min=$OPTARG ;;
	I) icon=$OPTARG ;;
	R) resources="$resources $OPTARG" ;;
	o) out=$OPTARG ;;
	N) sign=0 ;;
	h) usage; exit 0 ;;
	*) usage >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))

[ $# -eq 1 ] || { usage >&2; exit 2; }
binary=$1
[ -f "$binary" ] || die "no such binary: $binary"
[ -x "$binary" ] || die "not executable: $binary"

base=$(basename "$binary")
[ -n "$name" ] || name=$base
[ -n "$id" ] || id=com.example.$name
[ -n "$out" ] || out=$(dirname "$binary")
for v in "$name" "$id" "$version" "$build" "$min"; do
	plain "$v"
done
[ -z "$icon" ] || { [ -f "$icon" ] || die "no such icon: $icon"; }
for dir in $resources; do
	[ -d "$dir" ] || die "no such resource directory: $dir"
done

app=$out/$name.app
[ ! -e "$app" ] || die "$app is already there: remove it first"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"

cp "$binary" "$app/Contents/MacOS/$base"
chmod +x "$app/Contents/MacOS/$base"
if [ -n "$icon" ]; then
	cp "$icon" "$app/Contents/Resources/$(basename "$icon")"
fi
for dir in $resources; do
	# the directory's contents, hidden files and all, beside the icon
	(cd "$dir" && tar cf - .) | (cd "$app/Contents/Resources" && tar xf -)
done

icon_key=
if [ -n "$icon" ]; then
	icon_key="	<key>CFBundleIconFile</key>
	<string>$(basename "$icon")</string>
"
fi

cat >"$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>
	<string>en</string>
	<key>CFBundleExecutable</key>
	<string>$base</string>
	<key>CFBundleIdentifier</key>
	<string>$id</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundleName</key>
	<string>$name</string>
	<key>CFBundleDisplayName</key>
	<string>$name</string>
	<key>CFBundlePackageType</key>
	<string>APPL</string>
	<key>CFBundleShortVersionString</key>
	<string>$version</string>
	<key>CFBundleVersion</key>
	<string>$build</string>
	<key>LSMinimumSystemVersion</key>
	<string>$min</string>
	<key>NSHighResolutionCapable</key>
	<true/>
	<key>NSSupportsAutomaticGraphicsSwitching</key>
	<true/>
$icon_key</dict>
</plist>
PLIST

printf 'APPL????' >"$app/Contents/PkgInfo"

# the plist is well-formed XML and a property list (plutil is macOS's own)
if command -v plutil >/dev/null 2>&1; then
	plutil -lint "$app/Contents/Info.plist" >/dev/null || die "the Info.plist does not lint"
fi

if [ "$sign" = 1 ]; then
	if command -v codesign >/dev/null 2>&1; then
		codesign --force --sign - "$app" >/dev/null 2>&1 ||
			die "codesign could not sign $app"
	else
		echo "macapp: no codesign here: $app is not signed" >&2
	fi
fi

echo "$app"
