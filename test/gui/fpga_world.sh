#!/bin/sh
# Usage: sh test/gui/fpga_world.sh /path/to/gyr-fpga /path/to/minepga
set -eu
worker=${1:?pass the FPGA worker}
mine=${2:?pass a trusted MinePGA checkout}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-world.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root="$tmp/rtl project"
mkdir -p "$root/src" "$root/tools"
cp "$mine/src/mc_worldgen.sv" "$mine/src/mc_gen_rom.hex" "$mine/src/mc_gen_rom.svh" "$mine/src/mc_palette.svh" "$root/src/"
cp "$mine/tools/gen_world.py" "$root/tools/"
execute() {
    action=$1
    shift
    if ! bounded 90 "$worker" "$action" "$root" "$root/src/mc_worldgen.sv" "$@" >"$tmp/log"; then
        tail -10 "$tmp/log" | cut -c1-240 >&2
        exit 1
    fi
}
execute world 25565 -32768 32767
test "$(grep -c '^N' "$tmp/log")" -eq 48
execute compare-world 0xDEADBEEF -56 -49
grep -q '^M.*RTL matches all' "$tmp/log"
grep -q '^W.*accepted.mismatch' "$tmp/log"
test -s "$root/.gyr/fpga/world.vcd"
# Alter one high nibble in the model only. The first CA array byte
# contains the block at (15, 48, 0), i.e. cell 800 of the preview.
cat >>"$root/tools/gen_world.py" <<'PY'

_real_stream = world_stream
def world_stream(*args, **kwargs):
    data = bytearray(_real_stream(*args, **kwargs))
    _, params = load_template()
    data[params["GEN_PRO_LEN"] + params["GEN_CA_LEN"]] ^= 0x10
    return bytes(data)
PY
execute compare-world 25565 8 8
grep -q '^M.*1 byte difference' "$tmp/log"
grep -q '^X.*Block 15, 48, 0.*Cycle [0-9].*800$' "$tmp/log"
stamp=$(awk -F '\t' '$1=="X" {print $4}' "$tmp/log")
test "$stamp" -gt 0
grep '^W.*accepted.mismatch' "$tmp/log" | grep -q "${stamp}=1 "
cat >"$root/.gyr/fpga/world-events.txt" <<'DATA'
water 10 25565 10 -46 63 32 1 0
fall 30 25565 35 -46 63 32 59 42
fall 50 25565 55 12 68 8 67 62
join 70 25565 0 spawn
join 80 25565 1 40358000000000004051c00000000000c01100000000000041200000c0a00000
join 90 25565 1 4035800000000000c050000000000000c01100000000000041200000c0a00000
DATA
execute world-events
grep -q '^V.*Water L1.*T10.*787$' "$tmp/log"
grep -q '^V.*Fall 63.*59.*7 ticks.*787$' "$tmp/log"
grep -q '^V.*Fall 68.*T55.*F[[:space:]]*0$' "$tmp/log"
execute world-events 3
grep -q '^V.*Fall 68.*T55.*F[[:space:]]*1181$' "$tmp/log"
grep -q '^V.*P0.*Spawn.*70 ns.*1177$' "$tmp/log"
grep -q '^V.*Invalid save.*spawn.*90 ns.*1177$' "$tmp/log"
execute world-events 5
grep -q '^M.*21 -5 5' "$tmp/log"
grep -q '^V.*P1.*Saved 21.5, 71, -4.25.*yaw 10.*pitch -5.*80 ns.*1318$' "$tmp/log"
echo 'PASS  MinePGA world map, RTL comparison, mismatch cycle, saved positions and activity'
