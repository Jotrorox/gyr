#!/bin/sh
# test/msl/run.sh GYR ROOT: the Metal Shading Language the msl engine
# writes for the five test shaders is what the OS's compiler accepted
# (docs/gpu.md §10.7). The golden cases (test/msl/*.gyr, run by the golden
# runner) hold each shader's source with its bytes and checksum; this
# script holds each "msl: L lines, B bytes, fnv1a H" line of their
# .expected files to test/msl/fixtures.txt, which test/msl/fixture.sh
# writes on a Mac (newLibraryWithSource, fast math off; not needed here).
# A source that changed is a failure until fixture.sh has compiled it
# again.
set -u
ROOT=${2:?usage: run.sh GYR ROOT}
fx=$ROOT/test/msl/fixtures.txt
fail=0
n=0
for exp in "$ROOT"/test/msl/*.expected; do
	base=${exp##*/}
	mt=${base%.expected}.gyr
	line=$(sed -n 's/^  msl: [0-9]* lines, \([0-9]*\) bytes, fnv1a \([0-9a-f]*\)$/\1 \2/p' "$exp")
	[ -n "$line" ] || continue
	n=$((n + 1))
	if ! grep -qx "$mt $line valid" "$fx"; then
		echo "FAIL $mt: $line is not in test/msl/fixtures.txt ($(grep "^$mt " "$fx")); run test/msl/fixture.sh on a Mac"
		fail=1
	fi
done
if [ "$n" -lt 5 ]; then
	echo "FAIL test/msl: $n shaders in the goldens, the test shaders are 5"
	fail=1
fi
# The engine picks std.gpu's backend and its libraries (docs/gpu.md
# §10.1): test/hw/gpu/compute on macOS loads libobjc, Metal, QuartzCore
# and Foundation and no Vulkan loader; with [shader] engine = "spirv"
# (test/msl/toml_spirv) or --shader-engine spirv the loader and no Metal.
GYR=${1:?usage: run.sh GYR ROOT}
case $GYR in /* | [A-Za-z]:/*) ;; *) GYR=$PWD/$GYR ;; esac
needed() { "$GYR" size --std "$ROOT/std" "$@" 2>&1 | sed -n 's/^needed: //p'; }
m=$(needed --host macos-aarch64 "$ROOT/test/hw/gpu/compute")
case $m in
*vulkan* | *MoltenVK*) echo "FAIL msl: the Metal build of test/hw/gpu/compute loads a Vulkan library: $m"; fail=1 ;;
*libobjc.A.dylib*Metal.framework*QuartzCore.framework*Foundation.framework*) ;;
*) echo "FAIL msl: the Metal build of test/hw/gpu/compute needs: $m"; fail=1 ;;
esac
for v in "--host macos-aarch64 --shader-engine spirv $ROOT/test/hw/gpu/compute" "$ROOT/test/msl/toml_spirv"; do
	# shellcheck disable=SC2086
	s=$(needed $v)
	case $s in
	*Metal* | *objc*) echo "FAIL msl: a spirv build ($v) loads Metal: $s"; fail=1 ;;
	*libvulkan*) ;;
	*) echo "FAIL msl: a spirv build ($v) needs: $s"; fail=1 ;;
	esac
done
[ "$fail" = 0 ] && echo "msl: $n shaders, each as the OS's Metal compiler accepted it; the Metal image loads no Vulkan library, the spirv one no Metal"
exit "$fail"
