#!/bin/sh
# Exercise profiling on a known graph and real Gowin, iCE40 and ECP5 layouts.
# Usage: sh test/gui/fpga_profile.sh /absolute/path/to/gyr-fpga
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
root=$(pwd)
invoke() {
    if bounded 180 "$worker" "$1" "$root" "$root/top.sv" >log; then return 0; fi
    tail -10 log >&2
    return 1
}
cat >fpga.json <<'JSON'
{
  "board":"Tang Primer 25K", "top":"top", "sources":["top.sv"],
  "constraints":"top.cst", "frequencyMHz":12,
  "profileBudgets":{"maxDepth":1,"maxFanout":1,"BRAM":0,"minPackingPercent":90,"minMHz":2000,"maxDropMHz":2}
}
JSON
cat >top.sv <<'SV'
module counter #(parameter integer WORDS=1024)(input logic clk, output logic data);
  logic [8:0] index = 0;
  (* ram_style="block" *) logic [7:0] words [0:WORDS-1];
  logic [7:0] value;
  always_ff @(posedge clk) begin
    index <= index + 1'b1;
    if (index[1]) words[index] <= index[8:1];
    value <= words[index];
  end
  assign data = ^value;
endmodule
module top(input logic clk, output logic led);
  counter #(.WORDS(512)) u0(.clk(clk), .data(led));
endmodule
SV
cat >top.cst <<'CST'
IO_LOC "clk" E2;
IO_LOC "led" G5;
CST
if invoke profile 2>/dev/null; then exit 1; fi
grep -q 'Run Synthesize' log
mkdir -p .gyr/fpga
cat >.gyr/fpga/design.json <<'JSON'
{"modules":{"top":{"cells":{
  "ff":{"type":"DFF","port_directions":{"D":"input","Q":"output"},"connections":{"D":[4],"Q":[1]},"attributes":{"src":"top.sv:6.1"}},
  "a":{"type":"LUT1","port_directions":{"I":"input","O":"output"},"connections":{"I":[1],"O":[2]},"attributes":{"src":"top.sv:7.1"}},
  "b":{"type":"LUT2","port_directions":{"I":"input","O":"output"},"connections":{"I":[1,2],"O":[4]},"attributes":{"src":"top.sv:8.1"}},
  "cyclic":{"type":"LUT1","port_directions":{"I":"input","O":"output"},"connections":{"I":[6],"O":[6]}}
},"netnames":{"count":{"bits":[1,2],"offset":4,"upto":1}}}}}
JSON
cat >.gyr/fpga/report.json <<'JSON'
{"critical_paths":[{"from":"posedge clk","to":"posedge clk","path":[
  {"type":"clk-to-q","delay":1},
  {"type":"routing","delay":1.5,"net":"count","sources":["top.sv:7.1-7.7","../outside.sv:30.1"]},
  {"type":"logic","delay":2}]}]}
JSON
invoke profile
grep -q '^p.*Warning.*Combinational feedback' log
grep -q '^p.*Warning.*maxDepth' log
grep -q '^p.*Fanout.*count\[5\].*2 loads' log
grep -q '^p.*Warning.*maxFanout' log
grep -q '^p.*Suggestion.*Pipeline.*top.sv:7' log
grep -q '^t.*2.500 ns.*top.sv[[:space:]]7$' log
if grep -q 'outside.sv' log; then exit 1; fi
awk -F '\t' '$1 == "t" { if ($2 < 1 || $2 > 100 || $5 <= last) exit 1; last=$5; n++ }
    END { if (n != 3) exit 1 }' log
invoke build
test -s .gyr/fpga/profile.json
grep -q '^R.*Warning.*BRAM' log
invoke profile
grep -q '^p.*Module.*u0.*counter.*BRAM' log
grep -q '^p.*Memory.*u0.words.*512 × 8.*22.2%' log
grep -q '^p.*Warning.*minPackingPercent' log
grep -q '^p.*Warning.*minMHz' log
invoke build
invoke profile
grep -q '^p.*History.*Resource change.*Unchanged' log
# Represent a faster earlier placement without another lengthy route.
python3 - <<'PY'
from pathlib import Path
import json
p = Path(".gyr/fpga/profile.json")
d = json.loads(p.read_bytes())
old = d["history"][-2]["clocks"]
for clock, speed in d["history"][-1]["clocks"].items():
    old[clock] = speed + 5.0
p.write_text(json.dumps(d))
PY
invoke profile
grep -q '^p.*Warning.*maxDropMHz' log
# Invalid cached counts must not overflow the sum across instances.
python3 - <<'PY'
from pathlib import Path
import json
p = Path(".gyr/fpga/profile.json")
d = json.loads(p.read_bytes())
d["placed"] = {"x":{"LUT":2**63-1}, "y":{"LUT":1}}
p.write_text(json.dumps(d))
PY
invoke profile
grep -q '^p.*Summary.*Synthesis estimate' log
invoke synth
invoke profile
grep -q '^p.*Summary.*Synthesis estimate' log
if grep -q '^p.*Timing' log; then exit 1; fi
# The iCE40 packer adds an extra _RAM suffix to the mapped memory name.
echo '{"top":"top","board":"iCEBreaker","constraints":"top.pcf"}' >fpga.json
printf 'set_io clk 21\nset_io led 23\n' >top.pcf
invoke build
invoke profile
grep -q '^p.*Memory.*u0.words.*512 × 8.*100.0%' log
echo '{"top":"top","board":"ULX3S-25F","constraints":"top.lpf"}' >fpga.json
printf 'LOCATE COMP "clk" SITE "G2";\nLOCATE COMP "led" SITE "B2";\n' >top.lpf
invoke build
invoke profile
grep -q '^p.*Memory.*u0.words.*512 × 8.*22.2%' log
echo '{"top":"top","board":"Tang Primer 25K","profileBudgets":{"maxDepth":true}}' >fpga.json
if invoke profile 2>/dev/null; then exit 1; fi
grep -q 'Invalid profileBudgets entry' log
echo 'PASS  mapped depth, feedback, fanout, source timing, physical RAM, budgets and build history'
