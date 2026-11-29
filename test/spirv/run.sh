#!/bin/sh
# test/spirv/run.sh GYR ROOT: the SPIR-V the Vulkan engine makes for the
# five test shaders is what spirv-val validated (docs/gpu.md §8). The
# golden cases (test/spirv/*.gyr, run by the golden runner) hold each
# stage's module as text with its words and checksum; this script holds
# each "spirv STAGE: N words, fnv1a H" line of their .expected files to
# test/spirv/fixtures.txt, which test/spirv/fixture.sh writes with
# spirv-tools (not needed here). A module that changed is a failure until
# fixture.sh has validated it again.
set -u
ROOT=${2:?usage: run.sh GYR ROOT}
fx=$ROOT/test/spirv/fixtures.txt
fail=0
n=0
for exp in "$ROOT"/test/spirv/*.expected; do
	base=${exp##*/}
	mt=${base%.expected}.gyr
	while read -r stage words fnv; do
		[ -n "$stage" ] || continue
		n=$((n + 1))
		line=$(grep "^$mt $stage " "$fx" | head -n 1)
		if [ -z "$line" ]; then
			echo "FAIL $mt $stage: not in test/spirv/fixtures.txt; run test/spirv/fixture.sh"
			fail=1
		elif [ "$line" != "$mt $stage $words $fnv valid" ]; then
			echo "FAIL $mt $stage: $words words, fnv1a $fnv, but the fixture has: $line; run test/spirv/fixture.sh"
			fail=1
		fi
	done <<EOF
$(sed -n 's/^  spirv \([^:]*\): \([0-9]*\) words, fnv1a \([0-9a-f]*\)$/\1 \2 \3/p' "$exp")
EOF
done
if [ "$n" -lt 8 ]; then
	echo "FAIL test/spirv: $n stages in the goldens, the five shaders have 8"
	fail=1
fi
[ "$fail" = 0 ] && echo "spirv: $n stages, each as spirv-val validated it"
exit "$fail"
