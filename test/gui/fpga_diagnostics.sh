#!/bin/sh
# Exercise FPGA analysis and testbench selection without any board access.
set -eu
worker=${1:?pass the path to the FPGA worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-diagnostics.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
root=$(pwd)
root=${root#/private}
check() {
    if bounded 30 "$worker" check "$root" "$root/top.sv" >log; then
        return 0
    fi
    return 1
}
mkdir sim rtl lint
echo '`define SIM_OK' >sim/simulation.svh
echo '`define RTL_OK' >rtl/synthesis.svh
echo '`define LINT_OK' >lint/lint.svh
cat >fpga.json <<'JSON'
{
  "board":"Tang Primer 25K", "top":"top", "testbench":"tb_one",
  "sources":["top.sv"], "tests":["tb_one.sv","tb_two.sv"],
  "simulationDefines":["SIMULATION"], "simulationIncludes":["sim"],
  "synthesisDefines":["IMPLEMENTATION"], "synthesisIncludes":["rtl"],
  "lintDefines":["LINTING"], "lintIncludes":["lint"],
  "reservedPorts":["RXD"], "strictDrivers":false
}
JSON
cat >top.sv <<'SV'
module top(input logic clk, output logic led);
    `ifdef SIMULATION
        `include "simulation.svh"
        `ifdef IMPLEMENTATION
            unexpected_synthesis_define fail();
        `endif
    `elsif IMPLEMENTATION
        `include "synthesis.svh"
    `else
        missing_phase_define fail();
    `endif
    `ifdef VERILATOR
        `ifdef LINTING
            `include "lint.svh"
        `else
            missing_lint_define fail();
        `endif
    `endif
    initial led = 0;
    always_ff @(posedge clk) led <= ~led;
endmodule
SV
for bench in tb_one tb_two; do
    echo "module $bench; logic clk; wire led; top dut(.*); endmodule" >"$bench.sv"
done
cat >top.cst <<'CST'
IO_LOC "clk" "E2"; // input
IO_PORT "clk" IO_TYPE=LVCMOS33 DRIVE=OFF BANK_VCCIO=3.3;
IO_LOC "led" G5;
IO_LOC "RXD" B3;
CST
check || { cat log; exit 1; }
grep -q 'Warning.*Initial driver compatibility' log
grep -q 'Reserved port RXD' log
grep -q '^P.*clk.*E2' log
if grep -q 'MULTIDRIVEN' log; then exit 1; fi

# Request a symbol from a parked testbench after opening a different one.
# The active testbench must follow each request.
frame() {
    printf 'Content-Length: %s\r\n\r\n%s' "${#1}" "$1"
}
{
    frame "{\"id\":1,\"method\":\"initialize\",\"params\":{\"rootUri\":\"file://$root\"}}"
    for bench in tb_one tb_two; do
        frame "{\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file://$root/$bench.sv\",\"text\":\"$(cat "$bench.sv")\"}}}"
    done
    frame "{\"id\":2,\"method\":\"textDocument/documentSymbol\",\"params\":{\"textDocument\":{\"uri\":\"file://$root/tb_two.sv\"}}}"
    frame "{\"id\":3,\"method\":\"textDocument/documentSymbol\",\"params\":{\"textDocument\":{\"uri\":\"file://$root/tb_one.sv\"}}}"
    frame '{"method":"exit"}'
} >in
if ! bounded 30 "$worker" lsp <in >out; then exit 1; fi
grep -q '"containerName":"tb_two"' out
grep -q '"containerName":"tb_one"' out

cp top.cst good.cst
echo 'IO_PORT "led" IO_TYPE=LVCMOS33' >>top.cst
if check; then exit 1; fi
grep -q 'after CST declaration' log
sed 's/"led" G5/"led" B3/' good.cst >top.cst
if check; then exit 1; fi
grep -q 'Pin B3 is assigned twice' log
mv good.cst top.cst

cp fpga.json good.json
sed 's/"strictDrivers":false/"strictDrivers":true/' good.json >fpga.json
if check; then exit 1; fi
grep -q 'multiple-always-assigns' log
sed 's/"LINTING"/"OTHER"/' good.json >fpga.json
if check; then exit 1; fi
grep -q 'missing_lint_define' log
sed 's/"LINTING"/"OTHER"/;s/"strictDrivers"/"lintEnabled":false,"strictDrivers"/' good.json >fpga.json
check || { cat log; exit 1; }
mv good.json fpga.json
sed 's/initial led = 0;/always_ff @(negedge clk) led <= 0;/' top.sv >bad.sv
mv bad.sv top.sv
if check; then exit 1; fi
grep -q 'multiple-always-assigns' log
echo 'PASS  phase-specific diagnostics, active testbench, driver policy and CST validation'
