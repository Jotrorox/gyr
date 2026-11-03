#!/bin/sh
# Builds the compiler with nothing but a C11 compiler and libc.
#
#   ./build.sh              ./mote, optimised (-O2), asserts on
#   DEBUG=1 ./build.sh      -O0 -g with AddressSanitizer and UBSan
#   COVERAGE=1 ./build.sh   -O0 -g --coverage (test/coverage.sh uses this)
#
# env: CC       compiler (default cc); must build clean with gcc and clang
#      OUT      output directory (default: the repository root)
#      TESTS=1  also build the unit tests into $OUT, all linked from one
#               set of per-file objects in $OUT/obj
#               (so a coverage build counts every binary's runs together)
#
# The default is one compiler invocation over src/*.c. NDEBUG is never
# defined: assert stays on in release builds, because a compiler that
# crashes loudly beats one that emits wrong bytes.

set -eu

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"

CC=${CC:-cc}
OUT=${OUT:-$root}
DEBUG=${DEBUG:-0}
COVERAGE=${COVERAGE:-0}
TESTS=${TESTS:-0}

warn="-std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes
      -Wmissing-prototypes -Wformat=2 -Wvla -Wno-unused-parameter"
if [ "$DEBUG" = 1 ]; then
	mode="-O0 -g -fno-omit-frame-pointer -fsanitize=address,undefined -DMOTE_DEBUG=1"
elif [ "$COVERAGE" = 1 ]; then
	mode="-O0 -g --coverage"
else
	mode="-O2"
fi
cflags="$warn $mode ${CFLAGS:-}"

version=$(sed -n "s/^ *version *: *'\([^']*\)'.*/\1/p" meson.build | head -n 1)
rev=$(git describe --always --dirty --abbrev=12 2>/dev/null || echo unknown)

gen=$(mktemp -d "${TMPDIR:-/tmp}/mote-build.XXXXXX")
trap 'rm -rf "$gen"' EXIT
sed "s/@MOTE_REV@/$rev/" src/rev.h.in > "$gen/rev.h"
inc="-Isrc -I$gen"
defs="-DMOTE_VERSION=\"${version:-0.0.0}\""

mkdir -p "$OUT"
if [ "$TESTS" != 1 ]; then
	# shellcheck disable=SC2086
	$CC $cflags $inc "$defs" -o "$OUT/mote" src/*.c
	exit 0
fi

mkdir -p "$OUT/obj"
objs=
for f in src/*.c; do
	o="$OUT/obj/$(basename "$f" .c).o"
	# shellcheck disable=SC2086
	$CC $cflags $inc "$defs" -c -o "$o" "$f"
	[ "$f" = src/main.c ] || objs="$objs $o"
done
# shellcheck disable=SC2086
$CC $cflags -o "$OUT/mote" "$OUT/obj/main.o" $objs
for t in test/unit/test_*.c; do
	# shellcheck disable=SC2086
	$CC $cflags $inc -Itest/unit -o "$OUT/$(basename "$t" .c)" "$t" $objs
done
