#!/bin/sh
# Check the actual state-machine record stream, including multi-module files,
# case labels, nonconsecutive encodings, one-hot dispatch and transitions via tasks.
set -eu
worker=${1:?pass the path to the FPGA worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-states.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
cat >top.sv <<'SV'
module ctrl(input logic clk);
  typedef enum logic [2:0] { WAIT=3'd2, LOAD=3'h5, RETURN } kind_t;
  kind_t state = WAIT;
  task automatic start;
    state <= LOAD;
  endtask
  // case (state) WAIT: state <= RETURN; endcase
  always @(posedge clk) begin
    case (state)
      WAIT: start();
      LOAD: state <= RETURN;
      RETURN: state <= WAIT;
    endcase
  end
endmodule
module top(input logic clk);
  ctrl two(clk);
  typedef enum { S_BOOT, S_DONE, S_COUNT } mode_t;
  logic [1:0] st = 1;
  function automatic logic [1:0] oh(input mode_t mode);
    return 1 << mode;
  endfunction
  always @(posedge clk)
    case (1'b1)
      st[S_BOOT]: st <= oh(S_DONE);
      st[S_DONE]: st <= oh(S_BOOT);
    endcase
endmodule
SV
echo 'module tb_top; logic clk; top dut(clk); endmodule' >tb_top.sv
if ! bounded 15 "$worker" states "$tmp" "$tmp/top.sv" >info; then cat info; exit 1; fi
awk -F '\t' '
  $1=="I" { machine=$2; header[machine]=$3 }
  $1=="S" { names[machine,$2]=$3; lines[machine,$2]=$5 }
  $1=="E" { edges[machine,$2,$3]=1; n++ }
  END {
    if (header["ctrl.state"] != "0|tb_top.dut.two.state" || header["top.st"] != "1|tb_top.dut.st") exit 1
    if (names["ctrl.state","LOAD"] != 5 || names["ctrl.state","RETURN"] != 6 || lines["ctrl.state","WAIT"] != 10) exit 1
    if (!edges["ctrl.state",0,1] || !edges["ctrl.state",1,2] || !edges["ctrl.state",2,0]) exit 1
    if (!edges["top.st",0,1] || !edges["top.st",1,0] || n != 5 || names["top.st","S_COUNT"] != "") exit 1
  }
' info || { cat info; exit 1; }
echo 'PASS  encoded and one-hot state machines, task transitions and instance paths'
