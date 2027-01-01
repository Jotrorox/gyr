#!/bin/sh
# macOS integration tests with OSS CAD Suite. No board or USB access.
# Usage: sh test/gui/fpga.sh /absolute/path/to/gyr-fpga
set -eu
worker=${1:?pass the path to the FPGA worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-fpga.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
swiftc "$repo/test/gui/fpga_uart.swift" -o "$tmp/uart-test"
if ! bounded 10 "$tmp/uart-test" "$worker"; then exit 1; fi
mkdir "$tmp/rtl project"
cd "$tmp/rtl project"
root=$(pwd)
root=${root#/private}
invoke() {
    action=$1
    shift
    if bounded 120 "$worker" "$action" "$root" "$root/top.sv" "$@" >log; then
        return 0
    fi
    tail -25 log >&2
    return 1
}
cat >top.sv <<'VERILOG'
module counter #(parameter WIDTH = 4) (input logic clk, output logic led);
    logic [WIDTH-1:0] q = 0;
    always_ff @(posedge clk) q <= q + 1'b1;
    assign led = q[WIDTH-1];
endmodule
module top(input logic clk, output logic led);
    counter #(.WIDTH(3)) dut(.clk(clk), .led(led));
endmodule
VERILOG
cat >top_tb.sv <<'VERILOG'
module top_tb;
    logic clk = 0;
    wire led;
    top dut(.*);
    always #5 clk = ~clk;
    initial begin
        $dumpfile("trace.vcd");
        $dumpvars(0, top_tb);
        #40 assert(led) else $fatal(1, "expected led");
        #10 $finish;
    end
endmodule
VERILOG
invoke settings
test -s fpga.json
invoke board iCEBreaker
grep -q 'WIDTH=3.*.clk(clk).*led(led)' log
invoke pin clk 21
invoke pin led 23
grep -q '^set_io led 23' top.pcf
if invoke pin led 21 2>/dev/null; then exit 1; fi
grep -q 'in use' log
grep -q '^set_io led 23' top.pcf
if invoke program invalid-board 2>/dev/null; then exit 1; fi
grep -q 'confirm' log
invoke check
editor="$(dirname "$worker")/Gyr Code"
if [ -x "$editor" ]; then
    if ! bounded 45 env GYR_CODE_CONFIG="$tmp/config" GYR_CODE_FPGA_SMOKE="$root" "$editor" --headless; then
        exit 1
    fi
    echo 'PASS  bundled editor, Verible and project worker'
fi
compiler=${GYR:-$repo/build/gyr}
if [ ! -x "$compiler" ]; then compiler=$repo/build/gyr; fi
if [ -x "$compiler" ]; then
    if ! bounded 60 env GYR_CODE_FPGA_TEST="$root" PATH="$(dirname "$worker"):$PATH" \
        "$compiler" test "$repo/examples/code/src/lsp/lsp.gyr" >client.log 2>&1; then
        cat client.log >&2
        exit 1
    fi
    echo 'PASS  live FPGA diagnostics, hover, completion, references and definition'
fi
invoke instance 2
grep -q '.WIDTH(3)' log
invoke testbench 6
awk -F '\t' '$1=="G" { print $2 }' log >generated.sv
grep -q 'module top_tb' generated.sv
grep -q 'dumpvars' generated.sv
invoke simulate
grep -q '^W.*top_tb.clk.*5=1' log
invoke wave
grep -q '^Z.*50' log
# Standalone recordings can sit beside an invalid project, and declarations
# and value changes may share lines. Only the settled value survives a tick.
mkdir traces
echo '{' >traces/fpga.json
cat >"traces/packed capture.VCD" <<'VCD'
$timescale 10
ps $end $scope module cpu $end
$var wire 8 a data [7:0] $end $var wire 1 ! clk $end
$var wire 8 a copy [7:0] $end $var real 1 % voltage $end
$upscope $end $enddefinitions $end
#0 $dumpvars bX a 0! r1.25 % $end
#3 b11 a 1! #5 0! 1! b11 a #7 bZ a 0! #8
VCD
if ! bounded 10 "$worker" wave "$root/traces" "$root/traces/packed capture.VCD" >log; then exit 1; fi
grep -q '^Z.*8.*10ps' log
grep -q '^W.*cpu.data.*0=xxxxxxxx 3=00000011 7=zzzzzzzz' log
grep -q '^W.*cpu.copy.*0=xxxxxxxx 3=00000011 7=zzzzzzzz' log
grep -q '^W.*cpu.clk.*0=0 3=1 7=0' log
grep -q '^W.*cpu.voltage.*0=r1.25' log
if grep -q '^D' log; then exit 1; fi
echo '#1 1!' >>"traces/packed capture.VCD"
if bounded 10 "$worker" wave "$root/traces" "$root/traces/packed capture.VCD" >log; then exit 1; fi
grep -q 'decreasing VCD timestamp' log
echo 'PASS  standalone VCD, timescale, bus aliases, X/Z and settled changes'
# A late transition must survive expansion of compact, time-stamped
# indices to more than 8 MiB of waveform samples.
awk 'BEGIN {
    print "$timescale 1ps $end"
    print "$var wire 8 ! gyr_play_st $end"
    print "$enddefinitions $end"
    for (i = 0; i < 400000; i++) printf "#500000%06d b%d !\n", i, i%2
    print "#724257250000 b10001 !"
}' >traces/long.vcd
if ! bounded 30 "$worker" wave "$root/traces" "$root/traces/long.vcd" >log; then exit 1; fi
grep -q '^Z[[:space:]]724257250000' log
LC_ALL=C grep -q '724257250000=00010001 ' log
echo 'PASS  late state changes in long server traces'
if command -v vcd2fst >/dev/null 2>&1; then
    vcd2fst .gyr/fpga/wave.vcd traces/fixture.fst
    if ! bounded 20 "$worker" wave "$root/traces" "$root/traces/fixture.fst" >log; then exit 1; fi
    grep '^Z' log | grep -F "$root/traces/fixture.fst" >/dev/null
    test ! -e traces/.gyr
    grep -q '^W.*clk' log
fi
sed 's/assert(led)/assert(!led)/' top_tb.sv >bad.sv
mv top_tb.sv good.sv
mv bad.sv top_tb.sv
if invoke simulate 2>/dev/null; then exit 1; fi
grep -q '^A.*40' log
grep -q '^W.*clk' log
mv good.sv top_tb.sv
invoke build
test -s .gyr/fpga/top.bin
grep -q '^R.*MHz' log
grep '^R' log | grep -F "$root/top.sv" >/dev/null
echo 'PASS  iCE40 bitstream, timing, Icarus, assertions, pin checks and templates'

cat >top.sby <<'FORMAL'
[options]
mode prove
depth 4
[engines]
smtbmc z3
[script]
read -formal proof.sv
prep -top proof
[files]
proof.sv
FORMAL
echo 'module proof(input a); always @* assert(a == a); endmodule' >proof.sv
invoke formal
grep -q 'DONE (PASS' log
echo 'module proof(input a); always @* assert(a); endmodule' >proof.sv
if invoke formal 2>/dev/null; then exit 1; fi
grep -q 'Counterexample' log
grep -q '^W' log
echo 'PASS  SymbiYosys proof and counterexample'

invoke board ULX3S-25F
invoke pin clk G2
invoke pin led B2
invoke build
test -s .gyr/fpga/top.bit
grep -q '^R.*Flip-flops' log
echo 'PASS  ECP5 bitstream and utilization'

sed '1a\
  "simulator": "verilator",
' fpga.json >changed.json
mv changed.json fpga.json
invoke simulate
grep -q '^W.*clk' log
echo 'PASS  Verilator simulation'
