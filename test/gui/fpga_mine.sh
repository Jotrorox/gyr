#!/bin/sh
# Exercise editor dispatch through the worker shipped in this bundle.
# Run only with trusted sources. All generated files go in a private copy.
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
mine=${2:?pass a trusted MinePGA checkout}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
editor="$(dirname "$worker")/Gyr Code"
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-mine.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root="$tmp/rtl project"
mkdir "$root"
cp -R "$mine/src" "$mine/tb" "$mine/tools" "$mine/constraints" "$root/"
if ! bounded 30 "$worker" tests "$root/src" "$root/src/mc_play.sv" >"$tmp/tests"; then
    tail -10 "$tmp/tests" >&2
    exit 1
fi
grep -q '^T.*tb_mc_server/login' "$tmp/tests"
if [ "${MINEPGA_ROUTE:-0}" = 1 ]; then
    if ! bounded 900 "$worker" build "$root" "$root/src/top.sv" >"$tmp/route"; then
        tail -10 "$tmp/route" | cut -c1-160 >&2
        exit 1
    fi
    test -s "$root/.gyr/fpga/design.json"
    test -s "$root/.gyr/fpga/top.fs"
fi
if ! bounded 360 env GYR_CODE_MINE_TEST="$root" GYR_CODE_CONFIG="$tmp/config" \
    "$editor" --headless </dev/null; then
    exit 1
fi
test ! -e "$root/fpga.json"
test -s "$root/.gyr/fpga/tb_mc_server.vcd"
if [ "${MINEPGA_FULL:-0}" = 1 ]; then
    # This includes the slow save, logout, reboot and late physics scenarios.
    if ! bounded 1500 "$worker" run-all "$root" "$root/src/top.sv" >"$tmp/all"; then
        tail -20 "$tmp/all" | cut -c1-160 >&2
        exit 1
    fi
    grep -q '^T.*PASS.*tb_mc_server/reload' "$tmp/all"
    grep -q '^T.*PASS.*tb_mc_worldgen/fallback' "$tmp/all"
    if ! bounded 30 "$worker" world-events "$root" "$root/src/top.sv" >"$tmp/events"; then exit 1; fi
    grep -q '^V.*Saved 21.5, 71, -4.25.*yaw 10.*pitch -5' "$tmp/events"
    grep -q '^V.*Water' "$tmp/events"
    grep -q '^V.*Fall' "$tmp/events"
    if ! bounded 60 "$worker" wave "$root" "$root/.gyr/fpga/tb_mc_server.vcd" >"$tmp/trace"; then exit 1; fi
    grep -q '^W.*gyr_play_st' "$tmp/trace"
    if grep -q '^L.*Trace preview limited' "$tmp/trace"; then exit 1; fi
    echo 'PASS  Full MinePGA simulation, saved positions, water, falling blocks and state capture'
fi
cmp "$root/tb/tb_mc_server.sv" "$mine/tb/tb_mc_server.sv"
