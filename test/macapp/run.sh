#!/bin/sh
# tools/macapp.sh: a macOS binary wrapped in a NAME.app bundle. The
# bundle's Info.plist (its keys read back with plutil), the executable in
# Contents/MacOS, a resource directory and an icon in Contents/Resources,
# the ad-hoc signature, the bundled binary run, and what the script
# refuses. A Mac only (plutil and codesign are macOS's); skipped with a
# line elsewhere.
#
# usage: sh test/macapp/run.sh GYR ROOT
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/macapp
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-macapp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

if [ "$(uname -s)" != Darwin ]; then
	echo "skip  macapp: $(uname -s) has no .app bundles"
	exit 0
fi

fail=0
ran=0
ok() { ran=$((ran + 1)); echo "ok    macapp $1"; }
bad() {
	ran=$((ran + 1))
	fail=$((fail + 1))
	echo "FAIL  macapp $1"
}

# the program that is bundled: prints one line
if ! bounded 300 "$gyr" build --host macos-aarch64 "$here/hello" -o "$tmp/hello" >"$tmp/build.log" 2>&1; then
	sed 's/^/  /' "$tmp/build.log"
	echo "FAIL  macapp: test/macapp/hello does not build"
	exit 1
fi

# a resource and an icon to put beside it
mkdir -p "$tmp/res/nested"
echo "a resource" >"$tmp/res/note.txt"
echo "nested" >"$tmp/res/nested/deep.txt"
: >"$tmp/icon.icns"

# ---- the bundle ----
app=$tmp/Demo.app
if ! bounded 60 sh "$root/tools/macapp.sh" -n Demo -i com.gyr.demo -v 2.1 -b 7 -m 12.0 -I "$tmp/icon.icns" -R "$tmp/res" -o "$tmp" "$tmp/hello" >"$tmp/macapp.log" 2>&1; then
	sed 's/^/  /' "$tmp/macapp.log"
	bad "tools/macapp.sh does not make a bundle"
else
	ok "tools/macapp.sh makes Demo.app"
fi

# what a bundle holds
for f in Contents/Info.plist Contents/PkgInfo Contents/MacOS/hello Contents/Resources/icon.icns Contents/Resources/note.txt Contents/Resources/nested/deep.txt; do
	if [ -f "$app/$f" ]; then
		ok "the bundle holds $f"
	else
		bad "the bundle lacks $f"
	fi
done
if [ -x "$app/Contents/MacOS/hello" ]; then
	ok "the bundled executable is executable"
else
	bad "the bundled executable is not executable"
fi

# the plist's keys
key() { plutil -extract "$1" raw -o - "$app/Contents/Info.plist" 2>/dev/null; }
check_key() {
	got=$(key "$1")
	if [ "$got" = "$2" ]; then
		ok "Info.plist $1 is $2"
	else
		bad "Info.plist $1 is \"$got\", not \"$2\""
	fi
}
if plutil -lint "$app/Contents/Info.plist" >/dev/null 2>&1; then
	ok "the Info.plist lints"
else
	bad "the Info.plist does not lint"
fi
check_key CFBundleExecutable hello
check_key CFBundleIdentifier com.gyr.demo
check_key CFBundleName Demo
check_key CFBundleDisplayName Demo
check_key CFBundlePackageType APPL
check_key CFBundleShortVersionString 2.1
check_key CFBundleVersion 7
check_key LSMinimumSystemVersion 12.0
check_key CFBundleIconFile icon.icns
check_key NSHighResolutionCapable true

# the signature, and the bundled program running
if codesign --verify --strict "$app" >/dev/null 2>&1; then
	ok "the bundle's ad-hoc signature verifies"
else
	bad "the bundle's signature does not verify"
fi
if bounded 60 "$app/Contents/MacOS/hello" >"$tmp/hello.out" 2>&1 && [ "$(cat "$tmp/hello.out")" = "hello from a bundle" ]; then
	ok "the bundled program runs"
else
	bad "the bundled program does not run: $(cat "$tmp/hello.out")"
fi

# ---- the defaults, and an unsigned bundle ----
if bounded 60 sh "$root/tools/macapp.sh" -N "$tmp/hello" >"$tmp/plain.log" 2>&1 && [ -d "$tmp/hello.app" ]; then
	if [ "$(plutil -extract CFBundleName raw -o - "$tmp/hello.app/Contents/Info.plist")" = hello ] &&
		[ "$(plutil -extract CFBundleIdentifier raw -o - "$tmp/hello.app/Contents/Info.plist")" = com.example.hello ] &&
		[ "$(plutil -extract CFBundleShortVersionString raw -o - "$tmp/hello.app/Contents/Info.plist")" = 1.0 ] &&
		[ ! -e "$tmp/hello.app/Contents/_CodeSignature" ]; then
		ok "the defaults are the binary's name, com.example.NAME and 1.0, and -N leaves it unsigned"
	else
		bad "the defaults are wrong"
	fi
else
	bad "tools/macapp.sh does not make hello.app from the defaults"
fi

# ---- what it refuses ----
if bounded 60 sh "$root/tools/macapp.sh" "$tmp/hello" >/dev/null 2>&1; then
	bad "it overwrote the bundle that was already there"
else
	ok "it refuses a bundle that is already there"
fi
if bounded 60 sh "$root/tools/macapp.sh" -n 'a<b' -o "$tmp" "$tmp/hello" >/dev/null 2>&1; then
	bad "it took a name with markup in it"
else
	ok "it refuses a name that is not a plain value"
fi
if bounded 60 sh "$root/tools/macapp.sh" -o "$tmp" "$tmp/nothing" >/dev/null 2>&1; then
	bad "it took a binary that is not there"
else
	ok "it refuses a binary that is not there"
fi
if bounded 60 sh "$root/tools/macapp.sh" -h >"$tmp/usage.log" 2>&1 && grep -q 'macapp.sh' "$tmp/usage.log"; then
	ok "-h prints the usage"
else
	bad "-h does not print the usage"
fi

echo "macapp: $ran runs, $fail failed"
[ "$fail" = 0 ]
