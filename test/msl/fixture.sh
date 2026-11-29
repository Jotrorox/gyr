#!/bin/sh
# test/msl/fixture.sh MOTE ROOT: the Metal Shading Language the msl engine
# writes for the five test shaders, compiled by the OS (docs/gpu.md §10.7).
# Not in the suite: it needs a Mac with a Metal device and the system's C
# compiler for test/msl/mslc.m (a test-only tool, as spirv-val is for
# test/spirv). For each golden case test/msl/NAME.mt it takes the source
# from the dump `mote check --shaders` prints (the lines under "  msl: …"),
# checks its bytes and FNV-1a against that line, compiles it with
# newLibraryWithSource as gpu.metal does (fast math off) and makes every
# kernel's pipeline state, and writes test/msl/fixtures.txt, a line a
# shader: NAME.mt BYTES FNV1A valid. test/msl/run.sh (in the suite) holds
# the goldens to it: a source that changed fails until this has compiled
# it again.
set -u
MOTE=${1:?usage: fixture.sh MOTE ROOT}
ROOT=${2:?usage: fixture.sh MOTE ROOT}
case $MOTE in /*) ;; *) MOTE=$PWD/$MOTE ;; esac
CC=${CC:-cc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/msl.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
if ! $CC -fobjc-arc -Wall -Werror -framework Metal -framework Foundation -o "$tmp/mslc" "$ROOT/test/msl/mslc.m"; then
	echo "FAIL msl: $CC of test/msl/mslc.m"
	exit 1
fi
out=$ROOT/test/msl/fixtures.txt
: >"$tmp/fx"
fail=0
for name in blur features handle histogram ints particles textured; do
	mt=$ROOT/test/msl/$name.mt
	(cd "$ROOT/test/msl" && "$MOTE" check --shaders --host macos-aarch64 "$name.mt") >"$tmp/$name.dump" 2>&1
	head=$(sed -n 's/^  msl: [0-9]* lines, \([0-9]*\) bytes, fnv1a \([0-9a-f]*\)$/\1 \2/p' "$tmp/$name.dump")
	if [ -z "$head" ]; then
		echo "FAIL msl: $name.mt: no msl line in its dump"
		fail=1
		continue
	fi
	# the source: the lines after the msl line up to the engine's, less four spaces
	awk '/^  msl: /{on=1; next} /^  engine msl:/{on=0} on { sub(/^    /, ""); print }' "$tmp/$name.dump" >"$tmp/$name.metal"
	res=$("$tmp/mslc" "$tmp/$name.metal")
	set -- $res
	if [ "$1 $2" != "$head" ]; then
		echo "FAIL msl: $name.mt: the source taken from the dump is $1 bytes, fnv1a $2; the dump says $head"
		fail=1
	fi
	if [ "${3:-}" != valid ]; then
		echo "FAIL msl: $name.mt: $res"
		fail=1
	fi
	echo "$name.mt $1 $2 ${3:-?}" >>"$tmp/fx"
	echo "$name.mt: $1 bytes, fnv1a $2, ${3:-?}"
done
if [ "$fail" = 0 ]; then
	cp "$tmp/fx" "$out"
	echo "wrote test/msl/fixtures.txt"
fi
exit "$fail"
