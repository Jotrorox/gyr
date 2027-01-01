#!/bin/sh
# Exercise replay metadata and an instrumented Icarus run on a private copy.
set -eu
worker=${1:?pass the path to gyr-fpga}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-debug.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root="$tmp/RTL source"
mkdir "$root"
cd "$root"
cat >fpga.json <<'JSON'
{"sources":["counter.sv"],"tests":["tb.sv"],"top":"counter","testbench":"tb"}
JSON
cat >counter.sv <<'SV'
`timescale 1ns/1ps
module counter(input wire clk, output reg [2:0] q = 0);
    logic ready = 1;
    typedef enum logic [1:0] { WAIT=0, ADD=2 } fsm_t;
    fsm_t st = WAIT;
    always_ff @(posedge clk) begin
        if (q <= 1) ready <= 0;
        else ready <= 1;
        case (st)
            WAIT: begin
                st <= ADD;
            end
            ADD: begin
                if (q == 1) q <= 1;
                else q <= q + 1;
                st <= WAIT;
            end
        endcase
        // Comment only: ready <= 0;
    end
    logic active;
    always @* begin
        active = ready;  /* keep this attached to the original statement */
    end
endmodule
SV
cp counter.sv "$tmp/original"
cat >tb.sv <<'SV'
`timescale 1ns/1ps
module tb;
  reg clk=0;
  wire [2:0] q;
  counter dut(.*);
  always #5 clk = ~clk;
  initial begin
    $dumpfile("trace.vcd");
    $dumpvars(0, clk, q, dut.st);
    #61;
    if (q !== 1) $fatal(1);
    $finish;
  end
endmodule
SV
locations=$(printf '10\tcounter.sv\n14\tcounter.sv\n7\tcounter.sv\n23\tcounter.sv\n0\tready\n')
if ! bounded 40 "$worker" debug-run "$root" "$root/counter.sv" tb "$locations" >log; then
    tail -20 log >&2
    exit 1
fi
cmp counter.sv "$tmp/original"
grep -q '^b.*WAIT.*E0|counter.st|tb.dut.st.*counter.sv[[:space:]]10$' log
grep -q '^b.*ADD.*E2|counter.st|tb.dut.st.*counter.sv[[:space:]]13$' log
grep -q '^d.*ready.*D|counter.ready|tb.dut.ready.*counter.sv[[:space:]]7$' log
if grep -q '^d.*[[:space:]]19$' log; then exit 1; fi
if grep -q '^d[[:space:]]q[[:space:]].*[[:space:]]7$' log; then exit 1; fi
grep -q '^W.*tb.dut.ready.*5000=0' log
grep -q '^W.*gyr_bp_counter_10.*5000=1 25000=0 45000=1 ' log
# A repeated same-value write is invisible on q but still hits its source marker.
grep -q '^W.*gyr_bp_counter_14.*35000=1 55000=0 ' log
grep -q '^W.*gyr_bp_counter_7.*5000=1 15000=0 ' log
# An implicit sensitivity list must not retrigger on its own probe.
grep -q '^W.*gyr_bp_counter_23.*5000=1 ' log
grep -q '^W.*tb.q.*0=000 15000=001 ' log
if ! bounded 20 "$worker" debug "$root" "$root/counter.sv" >log; then exit 1; fi
grep -q '^W.*gyr_bp_counter_14.*35000=1' log
if ! bounded 20 "$worker" debug "$root" "$root/counter.sv" loaded >log; then exit 1; fi
if grep -q '^W' log; then exit 1; fi
grep -q '^d.*counter.q' log
sed 's/if (q !== 1)/if (q == 1)/' tb.sv >fail.sv
mv fail.sv tb.sv
if bounded 40 "$worker" debug-run "$root" "$root/counter.sv" tb "$locations" >log; then
    exit 1
fi
grep -q '^d.*counter.q' log
grep -q '^W.*gyr_bp_counter_14.*35000=1 55000=0 ' log
grep -q '^T.*tb.*FAIL' log
sed 's/if (q == 1)/if (q !== 1)/' tb.sv >pass.sv
mv pass.sv tb.sv
for reject in '19 counter.sv' '99999 counter.sv' '1 ../original'; do
    if bounded 20 "$worker" debug-run "$root" "$root/counter.sv" tb "$(printf '%s\t%s' "${reject% *}" "${reject#* }")" >log; then
        exit 1
    fi
done
cmp counter.sv "$tmp/original"
echo 'PASS  Debug mapping, conditional writes, exact statement hits, watches, replay and source isolation'
