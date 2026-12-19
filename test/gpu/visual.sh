#!/bin/sh
# Check the actual incremental scene, including unchanged pixels across
# pass breaks, and the pixels written by a compute dispatch.
set -eu
gyr=${1:?usage: visual.sh GYR ROOT HOST ENGINE}
root=$2 host=$3 engine=$4
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-visual.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
ext=
case "$host" in windows-*) ext=.exe ;; esac
bounded 180 "$gyr" build --gpu-debug --host "$host" --shader-engine "$engine" "$root/test/gpu/visual" -o "scene$ext" || exit 1
export GYR_GPU_FRAME=2
unset GYR_GPU_VISUAL
bounded 120 "./scene$ext" 2>plain || exit 1
grep -q '^gpu: frame 2$' plain
if grep -Eq '^gpu: (time|preview|rgba) ' plain; then exit 1; fi
export GYR_GPU_VISUAL=1
bounded 120 "./scene$ext" 2>scene.log || exit 1
# On queues without timestamps the driver may omit all timing records.
awk -v engine="$engine" '
/^gpu: frame / { frames++; if ($3 != 2) bad=1 }
/^gpu: draw / { draws++; timed=0 }
/^gpu: time ns=[0-9]+$/ { if (timed || draws==0 || draws==images) bad=1; timed=1; times++ }
/^gpu: preview role=texture .* width=40 height=24 w=40 h=24$/ { textures++; row=0; texture=1 }
/^gpu: preview role=frame .* width=80 height=48 w=80 h=48$/ {
    images++; row=0; texture=0; if (images!=draws) bad=1
}
/^gpu: rgba / {
    if (length($3)!=(texture ? 320 : 640)) bad=1
    if (row==0 && substr($3,1,8)!="2c2368ff") bad=1
    if (!texture) {
        if (row==17) sun[images]=substr($3,52*8+1,8)
        if (row==21) rock[images]=substr($3,9*8+1,8)
        if (row==47) bank[images]=substr($3,1,8)
    }
    row++; rows++
}
END {
    if (bad || frames!=1 || textures!=1 || images!=4 || draws!=4 || rows!=216 ||
        ((times || engine=="msl") && times!=4) ||
        sun[1]==sun[2] || sun[2]!=sun[4] || rock[2]==rock[3] || rock[3]!=rock[4] ||
        bank[3]==bank[4] || bank[4]!="10102bff") exit 1
}' scene.log || { echo "FAIL  GPU step pixels or timestamps ($engine)"; grep -v '^gpu: rgba ' scene.log; exit 1; }

export GYR_GPU_FRAME=12
bounded 180 "$gyr" run --host "$host" --shader-engine "$engine" --gpu-debug "$root/test/gpu/draw" >draw.out 2>draw.log || exit 1
awk -f "$root/test/gpu/compare.awk" "$root/test/gpu/expected/draw.txt" draw.out
awk '
/^gpu: dispatch store.run / { active=1; next }
/^gpu: (preview|time) / { next }
/^gpu: rgba 004000ff804000ffff4000ffff4000ff$/ && active { found=1 }
{ active=0 }
END { if (!found) exit 1 }' draw.log
echo "ok    GPU visual stepping, textures and timings ($engine)"
