#!/bin/sh
# Exercise source probes, settled VCD samples and coverage baselines on a
# private design. Optional MINEPGA points at a trusted checkout.
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-cov.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root="$tmp/with spaces"
mkdir "$root"
cd "$root"
cat >ctrl.sv <<'SV'
module ctrl(input logic a,b,clk, output logic y);
    typedef enum logic [1:0] { WAIT=0, RUN=1, STOP=2 } state_t;
    state_t state = WAIT;
    always_ff @(posedge clk) begin
        if (a && b) y <= 1;
        else y <= 0;
        case (state)
          WAIT: if (a) state <= RUN;
          RUN: if (b) state <= STOP; else state <= WAIT;
          STOP: state <= WAIT;
          default: state <= WAIT;
        endcase
    end
endmodule
SV
cp ctrl.sv ../original
cat >tb.sv <<'SV'
module tb;
    logic a=0,b=0,clk=0,y;
    ctrl dut(.*);
    always #5 clk=~clk;
    initial begin
        $dumpfile("a.vcd"); $dumpvars;
        #10 a=1; #10 a=0; #10 $finish;
    end
endmodule
SV
echo '{"top":"ctrl","testbench":"tb","coverageEnabled":true}' >fpga.json
invoke() {
    action=$1
    shift
    if ! bounded 240 "$worker" "$action" "$root" "$root/ctrl.sv" "$@" >"$tmp/log"; then
        tail -10 "$tmp/log" | cut -c1-160 >&2
        exit 1
    fi
}
invoke simulate
test -s .gyr/fpga/tb.coverage.dat
cmp ctrl.sv ../original
invoke coverage
grep -q '^c.*Summary · Branch.*4/6' "$tmp/log"
grep -q '^c.*Summary · Condition.*6/8' "$tmp/log"
grep -q '^c.*FSM · ctrl.state.*2/3 states' "$tmp/log"
grep -q '^c.*Test .*RUN → STOP' "$tmp/log"
grep -q '^c.*Toggle .*tb.dut.b.*MISS' "$tmp/log"
if grep -q '^c.*__gyr_cov' "$tmp/log"; then exit 1; fi
grep -q '^g[[:space:]]PARTIAL.*ctrl.sv[[:space:]]5$' "$tmp/log"
grep -q '^g[[:space:]]MISS.*ctrl.sv[[:space:]]10$' "$tmp/log"
sed 's/#10 a=1;/#10 a=1; b=1;/' tb.sv >../changed
mv ../changed tb.sv
invoke simulate
invoke coverage
grep -q '^c.*Delta · Branch.*4/6.*5/6' "$tmp/log"
grep -q '^c.*FSM · ctrl.state.*3/3 states' "$tmp/log"
invoke coverage
grep -q '^c.*Delta · Branch.*4/6.*5/6' "$tmp/log"
touch -t 203712311200 ctrl.sv
invoke coverage
grep -q '^c.*Unknown · stale source' "$tmp/log"
if grep -q '^g[[:space:]]' "$tmp/log"; then exit 1; fi
touch ctrl.sv
echo 'PASS  Icarus branch and condition coverage, state edges, test suggestions, gutter and deltas'
# Equal-timestamp changes must settle before counting. X/Z breaks a
# sequence, and a missing state signal cannot make every edge a miss.
cat >sparse.vcd <<'VCD'
$scope module tb $end
$scope module dut $end
$var wire 1 ! a $end
$var wire 1 " b $end
$upscope $end $upscope $end
$enddefinitions $end
#0 0! 0"
#1 1! 0! x"
#2 1"
VCD
invoke coverage "$root/sparse.vcd"
grep -q '^c.*Toggle .*tb.dut.a.*MISS.*0/2' "$tmp/log"
grep -q '^c.*Toggle .*tb.dut.b.*UNKNOWN' "$tmp/log"
grep -q '^c.*Unknown .*Capture ctrl.state' "$tmp/log"
if grep -q '^c.*Summary · Branch' "$tmp/log"; then exit 1; fi
echo 'PASS  Delta-cycle settling and X/Z handling distinguish unknown from uncovered'
echo '{"top":"ctrl","testbench":"tb","simulator":"verilator","coverageEnabled":true}' >fpga.json
invoke simulate
invoke coverage
grep -q '^c.*Summary .*Verilator' "$tmp/log"
grep -q '^c.*Summary · Branch' "$tmp/log"
grep -q '^c.*Summary · Condition' "$tmp/log"
grep -q '^c.*Summary · Toggle' "$tmp/log"
echo 'PASS  Verilator native branch, expression and toggle counters'
if [ -n "${MINEPGA:-}" ]; then
    root="$tmp/mine"
    mkdir "$root"
    cp -R "$MINEPGA/src" "$MINEPGA/tools" "$MINEPGA/tb" "$MINEPGA/constraints" "$root/"
    cd "$root"
    echo '{"top":"top","includes":["src"],"coverageEnabled":true}' >fpga.json
    if ! bounded 120 "$worker" run-test "$root" "$root/src/mc_play.sv" tb_mc_server/ping >"$tmp/log"; then
        tail -10 "$tmp/log" | cut -c1-160 >&2
        exit 1
    fi
    if ! bounded 60 "$worker" coverage "$root" "$root/src/mc_play.sv" >"$tmp/log"; then exit 1; fi
    grep -q '^c.*Summary · Branch' "$tmp/log"
    grep -q '^c.*Module · mc_play' "$tmp/log"
    grep -q '^c.*FSM · mc_play.st.*131 states' "$tmp/log"
    cmp src/mc_play.sv "$MINEPGA/src/mc_play.sv"
    echo 'PASS  Instrumented MinePGA simulation and compressed one-hot state coverage'
fi
