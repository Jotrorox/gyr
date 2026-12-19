#!/bin/sh
# Build the process once, then export edits. Compare both compute
# values and rendered pixels before and after the reload in that process.
set -eu
gyr=${1:?usage: reload.sh GYR ROOT HOST ENGINE}
root=$2 host=$3 engine=$4
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reload.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
ext=
case "$host" in windows-*) ext=.exe ;; esac
src=$root/test/gpu/reload/src/main.gyr
bounded 180 "$gyr" build --gpu-debug --host "$host" --shader-engine "$engine" "$src" -o "app$ext" || exit 1
export_shader() {
	bounded 180 "$gyr" check --host "$host" --shader-engine "$engine" --emit-shaders . edit.gyr
}
cp "$src" edit.gyr
export_shader || exit 1
mv paint.gsh original.gsh
sed 's/out/output_buf/g' "$src" >edit.gyr
export_shader || exit 1
mv paint.gsh renamed.gsh
sed 's/workgroup 1/workgroup 2/' "$src" >edit.gyr
export_shader || exit 1
mv paint.gsh incompatible.gsh
sed 's/out\[id\] = 17/out[id] = 30 + id + 2/;s/simd(1.0, 0.0, 0.0, 1.0)/simd(0.0, 1.0, 0.0, 1.0)/' "$src" >edit.gyr
export_shader || exit 1
dd if=paint.gsh of=damaged.gsh bs=1 count=64 2>/dev/null
cp paint.gsh good.gsh
echo 'fn broken(' >>edit.gyr
if export_shader >invalid.log 2>&1; then echo 'FAIL  accepted invalid edit'; exit 1; fi
cmp good.gsh paint.gsh
export GYR_GPU_FRAME=3 GYR_GPU_RESOURCES=1
if ! bounded 120 "./app$ext" >out 2>trace; then cat trace out; exit 1; fi
printf '17 255 0\n32 0 255\n32 0 255\n17 255 0\n' >expected
diff -u expected out
cat trace
grep -q '^gpu: resource create buffer .* bytes=4$' trace
grep -q '^gpu: resource release texture .* bytes=4$' trace
grep -q '^gpu: frame 3$' trace
grep -q '^gpu: target image=.* size=1x1 format=' trace
grep -q '^gpu: pass scene colors=1 samples=1' trace
grep -q '^gpu: dispatch paint.change groups=1x1x1' trace
grep -q '^gpu: draw paint.corner/color instances=1 count=3' trace
grep -q '^gpu: bind paint.out bytes=4' trace
grep -q '^gpu: reload: stale shader handle' trace
[ "$(grep -c '^gpu: reload: shader interface changed' trace)" = 2 ]
grep -q '^gpu: reload: damaged shader file' trace
[ "$(grep -c '^gpu: frame ' trace)" = 2 ]
# The manual capture on frame two must coexist with continuous tracing.
# The inspector runs from outside the source tree, with spaces in both paths.
export GYR_GPU_FRAME=all GYR_GPU_VISUAL=1
if ! bounded 120 "./app$ext" >out 2>"live capture"; then cat "live capture" out; exit 1; fi
diff -u expected out
grep '^gpu: frame ' "live capture" >frames
printf 'gpu: frame 1\ngpu: frame 2\ngpu: frame 3\ngpu: frame 4\n' >expected
diff -u expected frames
[ "$(grep -c '^gpu: end frame ' "live capture")" = 4 ]
[ "$(grep -c '^gpu: rgba ff0000ff$' "live capture")" = 2 ]
[ "$(grep -c '^gpu: rgba 00ff00ff$' "live capture")" = 2 ]
unset GYR_GPU_FRAME GYR_GPU_RESOURCES GYR_GPU_VISUAL
bounded 180 "$gyr" gpu inspect --shader-engine "$engine" "live capture" --headless "frame view.png" || exit 1
printf '\211PNG\r\n\032\n' >signature
dd if="frame view.png" of=actual bs=8 count=1 2>/dev/null
cmp signature actual
echo "ok    gpu reload and inspection ($engine)"
