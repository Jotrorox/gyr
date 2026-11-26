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
#               (so a coverage build counts every binary's runs together),
#               and keep stage 0 as $OUT/mote-c
#      JOBS     compilers run at once (default: the processors online)
#      MOTE_C_DECODER=1  keep the deferred log's decoder in C (below)
#
# Two stages (docs/fmt.md §10.3): stage 0 is mote built from C alone,
# with the log decoder of src/fmt.c. On a machine whose own host the
# AArch64 backend builds for (macOS or Linux on AArch64), stage 0 then
# compiles std/fmt/decode, the same decoder written in Mote, into a
# relocatable object for this machine (mote build --lib --host, docs/
# export.md §10), and the final mote links that object in place of the C
# decoder: mote calls Mote code from its own binary. Elsewhere (x86-64,
# MOTE_C_DECODER=1, a coverage build) stage 0 is the final mote. The only
# tool beyond the C compiler is mote itself; `mote --version` says which
# decoder is linked.
#
# NDEBUG is never defined: assert stays on in release builds, because a
# compiler that crashes loudly beats one that emits wrong bytes.

set -eu

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"

CC=${CC:-cc}
OUT=${OUT:-$root}
DEBUG=${DEBUG:-0}
COVERAGE=${COVERAGE:-0}
TESTS=${TESTS:-0}
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}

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

# the host the AArch64 backend builds the decoder for: this machine's
host=
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) host=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) host=linux-aarch64 ;;
esac
if [ "${MOTE_C_DECODER:-0}" = 1 ] || [ "$COVERAGE" = 1 ]; then
	host=
fi

mkdir -p "$OUT"
if [ "$TESTS" = 1 ]; then
	obj=$OUT/obj
else
	obj=$gen/obj
fi
mkdir -p "$obj"

# every src/*.c to an object, JOBS at a time; a failure stops the build
# once the compilers running beside it have ended
pids=
n=0
failed=0
for f in src/*.c; do
	# shellcheck disable=SC2086
	$CC $cflags $inc "$defs" -c -o "$obj/$(basename "$f" .c).o" "$f" &
	pids="$pids $!"
	n=$((n + 1))
	if [ "$n" -ge "$JOBS" ]; then
		for p in $pids; do wait "$p" || failed=1; done
		pids=
		n=0
	fi
done
for p in $pids; do wait "$p" || failed=1; done
[ "$failed" -eq 0 ] || exit 1

objs=
for f in src/*.c; do
	[ "$f" = src/main.c ] || objs="$objs $obj/$(basename "$f" .c).o"
done

# stage 0: the C decoder
if [ -n "$host" ]; then
	stage0=$gen/mote0
	[ "$TESTS" = 1 ] && stage0=$OUT/mote-c
else
	stage0=$OUT/mote
fi
# shellcheck disable=SC2086
$CC $cflags -o "$stage0" "$obj/main.o" $objs

# stage 1: std/fmt/decode by stage 0, linked in place of the C decoder
cobjs=$objs
if [ -n "$host" ]; then
	"$stage0" build --lib --host "$host" --std "$root/std" std/fmt/decode/decode.mt \
		-o "$gen/decode.o" >"$gen/decode.txt" ||
		{ cat "$gen/decode.txt" >&2; echo "build.sh: stage 0 could not build std/fmt/decode (MOTE_C_DECODER=1 keeps the C decoder)" >&2; exit 1; }
	mobj=$obj/fmt_mote.o
	[ "$TESTS" = 1 ] || mobj=$gen/fmt_mote.o
	# shellcheck disable=SC2086
	$CC $cflags $inc "$defs" -DMOTE_DECODER "-DMOTE_DECODER_HOST=\"$host\"" -c -o "$mobj" src/fmt.c
	objs=
	for o in $cobjs; do
		[ "$o" = "$obj/fmt.o" ] || objs="$objs $o"
	done
	objs="$objs $mobj $gen/decode.o"
	# shellcheck disable=SC2086
	$CC $cflags -o "$OUT/mote" "$obj/main.o" $objs
fi

[ "$TESTS" = 1 ] || exit 0

for t in test/unit/test_*.c; do
	# shellcheck disable=SC2086
	$CC $cflags $inc -Itest/unit -o "$OUT/$(basename "$t" .c)" "$t" $objs
done
# the C decoder's unit test beside the Mote decoder's
if [ -n "$host" ]; then
	# shellcheck disable=SC2086
	$CC $cflags $inc -Itest/unit -o "$OUT/test_fmt_c" test/unit/test_fmt.c $cobjs
else
	rm -f "$OUT/test_fmt_c" "$OUT/mote-c"
fi
