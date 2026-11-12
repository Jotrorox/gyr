#!/bin/sh
# Builds the tools under tools/ (docs/manifest.md §16.4) with nothing but a
# C11 compiler and libc, with the compiler's warnings: OUT (default
# build-tools/) gets one binary per tools/*.c.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-cc}
OUT=${OUT:-$root/build-tools}
mkdir -p "$OUT"
for c in "$root"/tools/*.c; do
	b=$(basename "$c" .c)
	$CC -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes \
		-Wmissing-prototypes -Wformat=2 -Wvla -O2 -o "$OUT/$b" "$c"
done
