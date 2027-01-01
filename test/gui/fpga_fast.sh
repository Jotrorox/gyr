#!/bin/sh
# Exercise the compiled simulator in a private directory. The optional
# second argument is a trusted MinePGA checkout, never modified in place.
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
mine=${2:-${MINEPGA:-}}
case $mine in ""|/*) ;; *) mine=$PWD/$mine ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-verilator.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir "test project"
cd "test project"
invoke() {
    if bounded "${3:-240}" "$worker" run-test "$PWD" "$PWD/$1" "$2" >log; then
        return 0
    fi
    tail -10 log | cut -c1-160 >&2
    return 1
}
cat >top.sv <<'SV'
module top(input bit clk, output logic [7:0] q);
    always @(posedge clk) begin
        if (q[0] && q[1]) q <= q + 8'd5;
        else q <= q + 8'd1;
    end
endmodule
SV
cat >tb.sv <<'SV'
module tb;
    bit clk;
    logic [7:0] q;
    top dut(.*);
    always #5 clk = ~clk;
    initial begin
        $dumpfile("trace.vcd");
        $dumpvars(0, tb);
        $display("draw %0d", $urandom);
        if (!$test$plusargs("user_flag")) $fatal(1, "plusarg missing");
        repeat (21) @(negedge clk);
        $finish;
    end
endmodule
SV
cat >fpga.json <<'JSON'
{
  "top": "top",
  "testbench": "tb",
  "sources": ["top.sv"],
  "tests": ["tb.sv"],
  "plusargs": ["+user_flag"],
  "fastSimulation": true,
  "testOptions": {"tb": {"simulationSeed": 27}}
}
JSON
invoke tb.sv tb
grep -q 'Verilator.*seed 27' log
test -s .gyr/fpga/tb.vcd
grep '^L[[:space:]]draw ' log >first
invoke tb.sv tb
grep '^L[[:space:]]draw ' log >second
cmp first second
sed 's/"simulationSeed": 27/"simulationSeed": 39, "coverageEnabled": true/' fpga.json >changed
mv changed fpga.json
invoke tb.sv tb
grep -q 'Verilator.*seed 39' log
grep '^L[[:space:]]draw ' log >third
if cmp -s first third; then exit 1; fi
test -s .gyr/fpga/tb.coverage.dat
test -s .gyr/fpga/wave.coverage.dat
echo '{"testbench":"tb","simulator":"verilator","simulationSeed":0}' >fpga.json
if invoke tb.sv tb 2>/dev/null; then exit 1; fi
grep -q 'simulationSeed must be' log
echo 'PASS  Verilator per-test seeds, plusargs and coverage'

if [ -n "$mine" ]; then
    mkdir "$tmp/mine"
    cd "$tmp/mine"
    cp -R "$mine/src" "$mine/tb" "$mine/constraints" "$mine/tools" .
    echo '{"fastSimulation":true,"includes":["src"],"simulationSeed":1}' >fpga.json
    invoke tb/tb_mc_worldgen.sv tb_mc_worldgen
    grep -q '^T.*tb_mc_worldgen.*PASS' log
    grep -q '400 lookups' log
    grep -q '^W.*tb_mc_worldgen.dut.ph' log
    grep -q '^W.*tb_mc_worldgen.gyr_clk' log
    if grep -q '^L.*Trace preview limited' log; then exit 1; fi
    test -s .gyr/fpga/tb_mc_worldgen.vcd
    cmp tb/tb_mc_worldgen.sv "$mine/tb/tb_mc_worldgen.sv"
    echo 'PASS  MinePGA accelerated world reference, all lookups and selective capture'
    if [ "${MINEPGA_FULL:-0}" = 1 ]; then
        invoke tb/tb_mc_server.sv tb_mc_server 1500
        grep -q '^L.*IEEE binary32 DPI conversion' log
        grep -q '^T.*PASS.*tb_mc_server/health' log
        grep -q '^T.*PASS.*tb_mc_server/reload' log
        grep -q '^W.*tb_mc_server.gyr_play_st' log
        if grep -q '^L.*Trace preview limited' log; then exit 1; fi
        test -s .gyr/fpga/join_tx.hex
        test -s .gyr/fpga/join_tx.times
        cp .gyr/fpga/join_tx.hex "$tmp/full.hex"
        cp .gyr/fpga/join_tx.times "$tmp/full.times"
        invoke tb/tb_mc_server.sv tb_mc_server/login
        grep -q 'Compilation cache hit.*tb_mc_server.*verilator' log
        grep -q '^T.*PARTIAL.*tb_mc_server' log
        cmp "$tmp/full.hex" .gyr/fpga/join_tx.hex
        cmp "$tmp/full.times" .gyr/fpga/join_tx.times
        cmp tb/tb_mc_server.sv "$mine/tb/tb_mc_server.sv"
        echo 'PASS  Accelerated server health, save and replay scenarios'
    fi
    # A changed helper must keep its own semantics on the Icarus backend.
    sed 's/shortreal f;/shortreal   f;/' tb/tb_mc_server.sv >modified.sv
    mv modified.sv tb/tb_mc_server.sv
    invoke tb/tb_mc_server.sv tb_mc_server/ping
    grep -q '^L.*Using Icarus for a modified health packet check' log
    grep -q '^T.*PASS.*tb_mc_server/ping' log
    echo 'PASS  Fallback for modified health packet checks'
fi
