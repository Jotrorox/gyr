#!/bin/sh
# Exercise Slang instance binding and the actual Yosys graph. No board required.
set -eu
worker=$1
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/rtl project/.gyr/fpga"
cd "$tmp/rtl project"
root=$(pwd)
invoke() {
    if ! bounded 40 "$worker" schematic "$root" "$root/top.sv" "$1" >log; then
        tail -8 log >&2
        exit 1
    fi
}
cat >top.sv <<'HDL'
module child(input logic clk, rst_n, a, sel, output logic y);
    logic tmp;
    assign tmp = sel ? a : !y;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) y <= 0;
        else y <= tmp;
    end
endmodule
module top(input logic a, clk, rst_n, sel, output logic y);
    wire b;
    child c0(.y(b), .*);
    child c1(.a(b), .*);
    logic [7:0] mem [0:3];
    always_ff @(posedge clk) if (sel) mem[{a,b}] <= {8{y}};
endmodule
HDL
invoke rtl
grep -q '^n.*top.c0.y.*Register.*Clock clk.*Reset rst_n' log
grep -q '^n.*top.c1.tmp.*Mux' log
grep -q '^n.*top.mem.*Memory' log
awk -F '\t' '
    $1=="n" { name[count++]=$2 }
    $1=="e" { edge[name[$2],name[$3]]=$5 }
    END {
        if (edge["top.a","top.c0.a"]!=4 || edge["top.c0.y","top.b"]!=4 ||
            edge["top.b","top.c1.a"]!=4 || edge["top.c1.y","top.y"]!=4 ||
            edge["top.c0.clk","top.c0.y"]!=1 || edge["top.c1.rst_n","top.c1.y"]!=2 ||
            !(("top.c1.tmp","top.c1.y") in edge) || (("top.c0.tmp","top.c1.y") in edge) ||
            !(("top.a","top.mem") in edge) || (("top.mem","top.a") in edge)) exit 1
    }
' log
if ! bounded 40 yosys -q -p 'read_verilog -sv top.sv; prep -top top -flatten; write_json .gyr/fpga/design.json'; then exit 1; fi
invoke cells
grep -q '^n.*Register.*adff' log
grep -q '^n.*Mux.*mux' log
grep -q '^e.*CLK' log
# Verify lane separation, pin direction and timing overlay independently
# of Yosys version-specific naming and placement.
cat >.gyr/fpga/design.json <<'JSON'
{"modules":{"top":{
  "netnames":{"bus":{"bits":[2,3]},"q":{"bits":[4]}},
  "cells":{"reg1":{"type":"DFF","attributes":{"src":"top.sv:6.1-7.1"},
    "port_directions":{"D":"input","Q":"output"},"connections":{"D":[3],"Q":[4]}}}
}}}
JSON
cat >.gyr/fpga/report.json <<'JSON'
{"critical_paths":[{"path":[{"net":"bus[1]","to":{"cell":"reg1"},"delay":1.25}]}]}
JSON
invoke cells
grep -q '^n.*reg1.*Critical 1.250 ns.*top.sv[[:space:]]6$' log
awk -F '\t' '
    $1=="n" { name[count++]=$2 }
    $1=="e" { edge[name[$2],name[$3]]=$5 }
    END {
        if (edge["bus[1]","reg1"]!=6 || (("bus[0]","reg1") in edge) ||
            !(("reg1","q") in edge)) exit 1
    }
' log
echo 'PASS  RTL hierarchy, mapped pins, memory and mux detection, clock/reset wiring and critical paths'
