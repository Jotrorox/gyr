#!/bin/sh
# Exercise the generated capture circuit, including its serial transmitter.
# The port test connects only to a private pseudo terminal.
set -eu
worker=$1
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/rtl project"
cd "$tmp/rtl project"
root=$(pwd)
invoke() {
    action=$1
    shift
    if ! bounded 90 "$worker" "$action" "$root" "$root/top.sv" "$@" >log; then
        tail -10 log | cut -c1-160 >&2
        return 1
    fi
}
cat >top.sv <<'SV'
module counter(input wire clk, input wire rst, output wire out);
    reg [7:0] q = 0;
    wire hit = q == 22;
    assign out = q[0];
    always @(posedge clk) if (rst) q <= 0; else q <= q + 1;
endmodule
module top(input wire clk, input wire rst, output wire TXD);
    counter u_counter(.clk(clk), .rst(rst), .out(TXD));
endmodule
SV
cp top.sv original
echo '{"top":"top","board":"Tang Primer 25K","frequencyMHz":50,"analyzer":{"reset":"rst"}}' >fpga.json
invoke analyzer
grep -q '^a.*u_counter.q[[:space:]]*8' log
if invoke capture-build 'u_counter.q[10:9]' 16 4 rise 0 1 rtl 2>/dev/null; then exit 1; fi
if invoke capture-build 'u_counter.q' 16 16 rise 0 1 rtl 2>/dev/null; then exit 1; fi
mkdir -p .gyr/fpga
echo '{"board":"Tang Primer 25K","routed:BSRAM":56,"top":"top"}' >.gyr/fpga/timing-summary.json
if invoke capture-build 'u_counter.q' 16 4 rise 0 1 rtl 2>/dev/null; then exit 1; fi
grep -q 'BSRAM' log
rm .gyr/fpga/timing-summary.json
invoke capture-build 'u_counter.hit,u_counter.q[7:0]' 16 4 rise 0 1 rtl
cmp top.sv original
test ! -e .gyr/fpga/top.fs
dir=$(dirname "$(awk -F '\t' '$1 == "o" {print $4}' log)")
test -s "$dir/gyr_analyzer.sv"
# Replay the actual Yosys instrumented design under Icarus. The serial
# decoder samples each bit at its centre, including across ring wrap.
(
    cd "$dir"
    if ! bounded 30 yosys -q -p 'script instrument.ys; write_verilog -noattr instrumented.v'; then exit 1; fi
)
cat >tb.sv <<'SV'
module tb;
  reg clk=0, rst=1;
  wire tx;
  top dut(.clk(clk),.rst(rst),.TXD(tx));
  always #10 clk = !clk;
  initial begin #60 rst=0; #5000000 $fatal(1,"no frame"); end
  integer n, b, fd;
  reg [7:0] data;
  initial begin
    fd=$fopen("stream.bin","wb");
    for(n=0;n<46;n=n+1) begin
      @(negedge tx);
      #(434*30);
      for (b=0;b<8;b=b+1) begin data[b]=tx; #(434*20); end
      if(tx!==1 || (^data)===1'bx) $fatal(1,"UART error at %0d",n);
      $fwrite(fd,"%c",data);
    end
    $fclose(fd);
    $finish;
  end
endmodule
SV
if ! bounded 30 iverilog -g2012 -s tb -o sim "$dir/instrumented.v" tb.sv; then exit 1; fi
if ! bounded 30 vvp sim; then exit 1; fi
invoke capture-read "$root/stream.bin"
test -s .gyr/fpga/analyzer/capture.vcd
grep -q '^W.*analyzer.trigger.*80000=1 ' log
grep -q '^W.*u_counter.q.*0=00010010 .*80000=00010110 .*300000=00100001 ' log
dd if=stream.bin of=truncated.bin bs=1 count=44 2>/dev/null
if invoke capture-read "$root/truncated.bin" 2>/dev/null; then exit 1; fi
cp stream.bin damaged.bin
printf '\377' | dd of=damaged.bin bs=1 seek=18 conv=notrunc 2>/dev/null
if invoke capture-read "$root/damaged.bin" 2>/dev/null; then exit 1; fi
cmp stream.bin .gyr/fpga/analyzer/capture.bin
cat >synth.py <<'PY'
import os, pty, subprocess, sys, time
from pathlib import Path
with open('simulation.vcd', 'w') as f:
    print('$timescale 1ns $end\n$scope module tb $end\n$scope module u_counter $end', file=f)
    print('$var wire 1 ! hit $end\n$var wire 8 " q $end\n$upscope $end\n$upscope $end\n$enddefinitions $end', file=f)
    for i in range(40):
        print(f'#{20*i}\n{int(i==22)}!\nb{i:08b} "',file=f)
master, slave = pty.openpty()
try:
    with subprocess.Popen([sys.argv[1], 'capture-read', os.getcwd(), os.path.abspath('top.sv'), os.ttyname(slave)], stdout=subprocess.PIPE) as p:
        try:
            stream = Path('stream.bin').read_bytes()
            for _ in range(100):
                if p.poll() is not None:
                    break
                time.sleep(0.05)
                os.write(master, stream[12:] + stream)
            out = p.communicate(timeout=10)[0]
            assert p.returncode == 0 and b'analyzer.trigger' in out, out
        finally:
            if p.poll() is None:
                p.kill()
finally:
    os.close(slave)
    os.close(master)
PY
if ! bounded 25 python3 synth.py "$worker"; then exit 1; fi
invoke capture-compare "$root/simulation.vcd"
grep -q '^o[[:space:]]0 differing cycles' log
sed 's/b00011000/b00011001/' simulation.vcd >other.vcd
invoke capture-compare "$root/other.vcd" 440
grep -q '^o[[:space:]]1 differing cycle' log
grep -q '^W.*analyzer.mismatch.*120000=1' log
echo 'PASS  Hierarchical probes, BSRAM guard, pre/post capture, UART loopback, frame integrity and VCD comparison'
