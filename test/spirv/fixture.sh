#!/bin/sh
# test/spirv/fixture.sh GYR ROOT: the SPIR-V the engine makes for the test
# shaders, validated by spirv-tools (docs/gpu.md §8). Not in the suite:
# it needs spirv-as, spirv-val and spirv-dis (Homebrew's spirv-tools).
#
# For each test/spirv/*.gyr, `gyr check --shaders --host macos-aarch64
# --shader-engine spirv` (Vulkan, not macOS's default Metal)
# prints each stage's module as spirv-dis --raw-id writes it, with its
# words and an FNV-1a checksum of its bytes. This script assembles each
# text with spirv-as (--preserve-numeric-ids), checks that the bytes are
# the ones the checksum says (so the text is the module, word for word),
# that spirv-dis gives the same text back, and runs spirv-val
# --target-env vulkan1.1 --uniform-buffer-standard-layout on them (a
# uniform block is std430, the gpu layout's, which gpu.vulkan asks the
# device for); the results go to test/spirv/fixtures.txt,
# which test/spirv/run.sh (in the suite) holds the engine to.
set -u
GYR=${1:?usage: fixture.sh GYR ROOT}
ROOT=${2:?usage: fixture.sh GYR ROOT}
case $GYR in /* | [A-Za-z]:/*) ;; *) GYR=$PWD/$GYR ;; esac
for t in spirv-as spirv-val spirv-dis python3; do
	command -v "$t" >/dev/null 2>&1 || { echo "fixture.sh: $t is not installed (spirv-tools)"; exit 2; }
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/spirv.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
out=$ROOT/test/spirv/fixtures.txt
{
	echo "# test/spirv/fixtures.txt: each test shader's stages, as test/spirv/fixture.sh validated them"
	echo "# with $(spirv-val --version 2>&1 | head -n 1): FILE STAGE WORDS FNV1A RESULT (docs/gpu.md §8)"
} >"$tmp/fixtures"
fail=0
for f in "$ROOT"/test/spirv/*.gyr; do
	base=${f##*/}
	case $base in err_*) continue ;; esac   # the refusals have no modules
	(cd "${f%/*}" && "$GYR" check --shaders --host macos-aarch64 --shader-engine spirv "$base") >"$tmp/dump" 2>&1 || {
		echo "FAIL $base: gyr check --shaders failed"; cat "$tmp/dump"; fail=1; continue; }
	python3 -I - "$tmp/dump" "$tmp" <<'EOF' >"$tmp/stages" || fail=1
import re, sys
dump, tmp = sys.argv[1], sys.argv[2]
cur = None
for line in open(dump):
    m = re.match(r'  spirv (\S+): (\d+) words, fnv1a ([0-9a-f]{8})$', line.rstrip('\n'))
    if m:
        cur = m.group(1)
        print(cur, m.group(2), m.group(3))
        open('%s/%s.spvasm' % (tmp, cur), 'w').close()
        continue
    if cur and line.startswith('    '):
        open('%s/%s.spvasm' % (tmp, cur), 'a').write(line[4:])
    else:
        cur = None
EOF
	while read -r stage words fnv; do
		asm=$tmp/$stage.spvasm
		bin=$tmp/$stage.spv
		if ! spirv-as --target-env vulkan1.1 --preserve-numeric-ids "$asm" -o "$bin" 2>"$tmp/as.err"; then
			echo "FAIL $base $stage: spirv-as: $(head -n 1 "$tmp/as.err")"; fail=1; continue
		fi
		got=$(python3 -I -c '
import sys
h = 0x811C9DC5
data = bytearray(open(sys.argv[1], "rb").read())
data[8:12] = bytes(4)   # the generator word: spirv-as writes its own, the engine 0
for b in data:
    h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
print("%08x" % h)' "$bin")
		if [ "$got" != "$fnv" ]; then
			echo "FAIL $base $stage: the text assembles to fnv1a $got, the module's is $fnv"; fail=1
		fi
		spirv-dis --raw-id "$bin" 2>/dev/null | sed '3s/^; Generator: .*/; Generator: Khronos; 0/' >"$tmp/back"
		if ! cmp -s "$tmp/back" "$asm"; then
			echo "FAIL $base $stage: spirv-dis writes another text:"; diff "$asm" "$tmp/back" | head -n 10; fail=1
		fi
		if spirv-val --target-env vulkan1.1 --uniform-buffer-standard-layout "$bin" >"$tmp/val" 2>&1; then
			res=valid
		else
			res="invalid: $(head -n 1 "$tmp/val")"
			echo "FAIL $base $stage: spirv-val: $(head -n 3 "$tmp/val")"; fail=1
		fi
		echo "$base $stage $words $fnv $res" >>"$tmp/fixtures"
		[ "$res" = valid ] && echo "ok   $base $stage: $words words, spirv-val valid"
	done <"$tmp/stages"
done
cp "$tmp/fixtures" "$out"
[ "$fail" = 0 ] && echo "fixture.sh: every stage valid; $out written" || echo "fixture.sh: failures (the fixture records them)"
exit "$fail"
