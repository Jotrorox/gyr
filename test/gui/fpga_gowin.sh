#!/bin/sh
# Real synthesis, place-and-route and packing. No hardware commands.
# Usage: sh test/gui/fpga_gowin.sh /absolute/path/to/gyr-fpga
set -eu
worker=$1
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/primer test/rtl files"
cd "$tmp/primer test"
root=$(pwd)
invoke() {
    action=$1
    shift
    if bounded 120 "$worker" "$action" "$root" "$root/rtl files/top.sv" "$@" >log; then
        return 0
    fi
    tail -18 log >&2
    return 1
}
cat >"rtl files/top.sv" <<'HDL'
module top(input logic clk, output logic led);
    logic [1:0] q = 0;
    logic [3:0] words [0:3];
    initial $readmemh("mem.hex", words);
    always_ff @(posedge clk) q <= q + 1'b1;
    assign led = words[q][0];
endmodule
HDL
printf '0\n1\n0\n1\n' >mem.hex
cat >top.cst <<'CST'
IO_LOC "clk" E2;
IO_PORT "clk" IO_TYPE=LVCMOS33 PULL_MODE=NONE DRIVE=OFF BANK_VCCIO=3.3;
IO_LOC "led" "G8"; // originally G8
IO_PORT "led" IO_TYPE=LVCMOS33 PULL_MODE=NONE DRIVE=8 BANK_VCCIO=3.3;
CST
invoke board "Tang Primer 25K"
grep -q 'Tang Primer 25K' fpga.json
grep -q '^K.*G5' log
if invoke pin led E2 2>/dev/null; then exit 1; fi
grep -q 'in use' log
if invoke pin led Z42 2>/dev/null; then exit 1; fi
invoke pin led G5
grep -q '^IO_LOC "led" "G5"; // originally G8$' top.cst
grep -q '^IO_PORT "led" IO_TYPE=LVCMOS33' top.cst
invoke build
test -s .gyr/fpga/top.fs
test -s .gyr/fpga/timing-summary.json
grep -q '^R.*PASS.*MHz' log
grep -q '^L.*nextpnr-himbaechel.*GW5A-LV25MG121NES.*GW5A-25A' log
grep -q '^L.*gowin_pack.*top.fs' log
awk -F '\t' '$1 == "Y" { if ($2 != n || length($3) != 64 || $3 ~ /[^0-5BID]/) exit 1; n++ }
             END { if (n != 64) exit 1 }' log
sed '1a\
  "routingSeeds": [2,3], "mspiAsGPIO": true,
' fpga.json >changed
mv changed fpga.json
invoke sweep
grep -q '^L.*gowin_pack --mspi_as_gpio' log
grep -q '^R.*Route seed 2.*PASS' log
grep -q '^R.*Route seed 3.*PASS' log
grep -q '^R.*Selected placement.*Seed [23]' log
grep -q '^R.*unchanged' log
grep -q '^R.*Δ .*MHz' log
winner=$(awk -F '\t' '$2 == "Selected placement" { print $3 }' log)
invoke build
grep -q "^R.*Selected placement.*$winner" log
sed 's/\[2,3\]/[2,2]/' fpga.json >changed
mv changed fpga.json
if invoke sweep 2>/dev/null; then exit 1; fi
grep -q 'routingSeeds must' log
echo 'PASS  Tang Primer 25K, CST, ROM loading, seed sweep, floorplan, routing deltas'
