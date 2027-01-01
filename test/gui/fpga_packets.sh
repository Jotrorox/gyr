#!/bin/sh
# Usage: sh test/gui/fpga_packets.sh /path/to/gyr-fpga /path/to/minepga
# The source, ROM and all captures used here belong to a throwaway copy.
set -eu
worker=$1
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
mine=$(cd "$2" && pwd)
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-packets.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -R "$mine/src" "$mine/tools" "$mine/constraints" "$mine/tb" "$tmp/"
cd "$tmp"
root=$(pwd)
root=$(printf '%s\n' "$root" | sed 's,^/private/var/,/var/,')
decode() {
    if bounded 30 "$worker" packets "$root" "$root/src/top.sv" >packets.log; then return 0; fi
    return 1
}
if ! bounded 240 "$worker" run-test "$root" "$root/tb/tb_mc_server.sv" tb_mc_server/login >simulation.log; then
    tail -30 simulation.log
    exit 1
fi
cap=.gyr/fpga
test -s "$cap/tb_mc_server.vcd"
test -s "$cap/join_tx.times"
decode || { tail -12 packets.log; exit 1; }
grep -q '^C.*PASS.*tb_mc_server.vcd' packets.log
grep -q '^Q.*World model.*Match' packets.log
grep -q '^Q.*Join ROM.*Match' packets.log
grep -q '^J.*Login Success' packets.log
grep -q '^J.*Keep Alive' packets.log
awk -F '\t' 'NR==FNR { if (FNR==1) t=$1; next }
    $1=="J" { first=$4; exit }
    END { if (!t || first != t) exit 1 }' "$cap/join_tx.times" packets.log

# Flip one transmitted byte and assert both the expected byte and the
# exact simulation tick point to its recorded location.
cp "$cap/join_tx.hex" golden.hex
printf '{"packetExpected":"golden.hex"}\n' >fpga.json
awk 'NR==44 {$1="ff"} {print}' golden.hex >"$cap/join_tx.hex"
if decode; then exit 1; fi
grep -q '^J.*! 2 Config' packets.log
grep -q '^j.*Expected' packets.log
awk -F '\t' 'NR==FNR { if (FNR==44) t=$1; next }
    $1=="Q" && $2=="FAIL" && $3~/expected 01, got FF/ { bad=$4 }
    END { if (!t || bad != t) exit 1 }' "$cap/join_tx.times" packets.log

# Partial captures should still produce an inspectable frame and must
# never offer stale timing from an earlier simulation.
printf '03\n02\n' >"$cap/join_tx.hex"
if decode; then exit 1; fi
grep -q '^Q.*FAIL.*Declared length 3, 1 bytes remain' packets.log
grep -q '^C.*FAIL.*no timing' packets.log
if grep -q '^C.*tb_mc_server.vcd' packets.log; then exit 1; fi
echo 'PASS  MinePGA packet fields, timing, expected bytes, corruption and truncated framing'
