#!/bin/sh
# Inlining in studio grows frame past OPT_RANGE_MAX_CELLS. The other
# projects exercise loop motion in large functions. Always run the passes.
set -eu
gyr=$1
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-release.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

for name in casts byte_stores match_alternatives; do
	"$gyr" build --no-cache --release --host native "$root/test/release/$name.gyr" -o "$tmp/$name"
	"$tmp/$name"
done

# Adjacent serialized words in TLS records exercise the same store combining.
"$gyr" test --no-cache --release --host native "$root/std/tls/tests"

build() {
	echo "release: examples/$2 for $1"
	"$gyr" build --locked --no-cache --release --host "$1" "$root/examples/$2" -o "$tmp/$1.$2"
	test -s "$tmp/$1.$2"
}

build macos-aarch64 studio
build linux-x86_64 studio
build linux-aarch64 workspace
build macos-aarch64 code
build linux-x86_64 code
build linux-aarch64 code
