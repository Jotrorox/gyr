#!/bin/sh
# Build the Apple Silicon editor, worker and bundled Verible formatter.
# Supply a new destination directory to keep multiple builds side by side.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
gyr=${GYR:-$root/build/gyr}
if [ ! -x "$gyr" ]; then gyr=$root/build/gyr; fi
out=${1:-"$root/build/FPGA"}
mkdir -p "$out"
out=$(cd "$out" && pwd)
app="$out/Gyr Code.app"
zip="$out/Gyr-Code-FPGA-macOS-arm64.zip"
if [ -e "$app" ] || [ -e "$zip" ]; then
    echo "Choose a new output directory to keep the previous build." >&2
    exit 1
fi
cd "$root"
tmp=$(mktemp -d "$out/.package.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
version=v0.0-4318-g18044dc8
archive=verible-$version-macOS
cache=${VERIBLE_CACHE:-"$tmp"}
fetch() {
    if [ -f "$cache/$1" ]; then
        cp "$cache/$1" "$tmp/$1"
    else
        curl --fail --location --silent --show-error --retry 2 "$2" -o "$tmp/$1"
    fi
    printf '%s  %s\n' "$3" "$tmp/$1" | shasum -a 256 -c -
}
fetch verible.tgz "https://github.com/chipsalliance/verible/releases/download/$version/$archive.tar.gz" 9c85feaa630df1a2b05e262133eeef85bb61954a9470dcbd50e3747086007b2f
fetch verible-LICENSE "https://raw.githubusercontent.com/chipsalliance/verible/$version/LICENSE" 2cf0a64c57f5e72fc377e2db383e89658785686a0fcde9c24b0c6a4f405934e1
tar -xzf "$tmp/verible.tgz" -C "$tmp" "$archive/bin/verible-verilog-format"
stage="$tmp/Gyr Code.app"
"$gyr" build --release --bundle examples/code -o "$stage"
bin="$stage/Contents/MacOS"
swiftc -swift-version 6 -O -target arm64-apple-macosx11.0 examples/code/fpga/*.swift -o "$bin/gyr-fpga"
cp "$tmp/$archive/bin/verible-verilog-format" "$bin/"
mkdir -p "$stage/Contents/Resources"
cp "$tmp/verible-LICENSE" "$stage/Contents/Resources/Verible-LICENSE.txt"
cp examples/code/fpga/packets.py examples/code/fpga/gyr-world.py "$stage/Contents/Resources/"
codesign --force --sign - "$bin/gyr-fpga"
codesign --force --sign - "$bin/verible-verilog-format"
codesign --force --sign - "$stage"
codesign --verify --deep --strict --verbose=2 "$stage"
plutil -lint "$stage/Contents/Info.plist"
ditto -c -k --keepParent "$stage" "$tmp/app.zip"
mv "$stage" "$app"
mv "$tmp/app.zip" "$zip"
printf '%s\n' "$app" "$zip"
