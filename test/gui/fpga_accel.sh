#!/bin/sh
# Exercise real Icarus images, independent bench workers and trace replay.
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-speed.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root="$tmp/rtl project"
mkdir -p "$root/src" "$root/headers"
cd "$root"
invoke() {
    action=$1
    source=$2
    shift 2
    if bounded 60 "$worker" "$action" "$root" "$root/$source" "$@" >log; then
        return 0
    fi
    tail -10 log | cut -c1-160 >&2
    return 1
}
cat >fpga.json <<'JSON'
{"sources":["src/a.sv","src/b.sv"],"tests":["tb_a.sv","tb_b.sv"],
 "includes":["headers"],"simulationJobs":2,"top":"a"}
JSON
echo '`include "inner.svh"' >headers/options.svh
echo '`define VALUE 11' >headers/inner.svh
cat >src/a.sv <<'SV'
// Test interface wire connects this design to the outside.
`include "options.svh"
module a(output [7:0] q);
    assign q = `VALUE;
endmodule
SV
echo 'module b(output [7:0] q); assign q = 22; endmodule' >src/b.sv
for bench in a b; do
    cat >"tb_$bench.sv" <<SV
module tb_$bench;
  wire [7:0] q;
  $bench dut(q);
  initial begin
    \$display("a and b are independent benches");
    \$dumpfile("shared.vcd");
    \$dumpvars(0, tb_$bench);
    #1 \$display("value-$bench=%0d", q);
    #1 \$finish;
  end
endmodule
SV
done
invoke run-all src/a.sv
grep -q '2 independent benches' log
grep -q 'value-a=11' log
grep -q 'value-b=22' log
grep -q 'tb_a' .gyr/fpga/tb_a.vcd
grep -q 'tb_b' .gyr/fpga/tb_b.vcd
cmp .gyr/fpga/tb_b.vcd .gyr/fpga/wave.vcd
test ! -f shared.vcd
invoke tests src/a.sv
test "$(grep -c '^T.*PASS' log)" = 2
invoke run-all src/a.sv
test "$(grep -c 'Compilation cache hit' log)" = 2
grep -q 'value-a=11' log
invoke replay-test src/a.sv tb_a
grep -q '^r.*tb_a.vcd' log
if grep -q '› vvp' log; then exit 1; fi
echo 'PASS  Private concurrent simulations, deterministic output order, cached builds and replay'

# Preserve timestamps and byte count while changing a second-level include.
cp -p headers/inner.svh "$tmp/before"
echo '`define VALUE 33' >headers/inner.svh
touch -r "$tmp/before" headers/inner.svh
if invoke replay-test src/a.sv tb_a 2>/dev/null; then exit 1; fi
invoke run-affected headers/inner.svh
grep -q 'value-a=33' log
if grep -Eq '^T.*tb_b.*RUN|Compilation cache hit' log; then exit 1; fi
invoke run-affected headers/inner.svh
grep -q 'No changed test dependencies' log
invoke run-affected untracked.txt
if grep -q '^T.*RUN' log; then exit 1; fi
invoke run-test src/a.sv tb_a
grep -q 'Compilation cache hit' log
echo '#5' >>.gyr/fpga/tb_a.vcd
if invoke replay-test src/a.sv tb_a 2>/dev/null; then exit 1; fi
sed 's/"simulationJobs":2/"simulationCache":false/' fpga.json >changed
mv changed fpga.json
invoke run-test src/a.sv tb_a
if grep -q 'Compilation cache hit' log; then exit 1; fi
sed '/\$dump/d' tb_a.sv >changed
mv changed tb_a.sv
invoke run-test src/a.sv tb_a
test ! -e .gyr/fpga/tb_a.vcd
test ! -e .gyr/fpga/wave.vcd
echo 'PASS  Nested includes invalidate stale builds, affected benches, stale capture rejection'

# Both workers have live child simulators when the parent receives SIGTERM.
for bench in a b; do
    echo "module tb_$bench; initial forever #1; endmodule" >"tb_$bench.sv"
done
if ! bounded 40 python3 - "$worker" <<'PY'
from pathlib import Path
import json
import subprocess
import sys
root = Path.cwd()
with subprocess.Popen([sys.argv[1], "run-all", str(root), str(root / "src/a.sv")],
                      stdout=subprocess.PIPE, text=True) as proc:
    try:
        children = 0
        for line in proc.stdout:
            if "› vvp" in line:
                children += 1
                if children == 2:
                    proc.terminate()
                    break
        out = proc.communicate(timeout=10)[0]
        assert children == 2 and proc.returncode and "STOPPED" in out
        results = json.loads((root / ".gyr/fpga/test-results.json").read_text())
        assert all(results[key].startswith("STOPPED") for key in ["tb_a", "tb_b"]), results
    finally:
        if proc.poll() is None:
            proc.kill()
PY
then exit 1; fi
echo 'PASS  Parallel stop updates each test status'

if [ -n "${MINEPGA:-}" ]; then
    root="$tmp/mine"
    mkdir "$root"
    cp -R "$MINEPGA/src" "$MINEPGA/tb" "$MINEPGA/tools" "$MINEPGA/constraints" "$root/"
    cd "$root"
    echo '{"includes":["src"],"testOptions":{"tb_mc_server":{"debugSignals":["dut.u_play.af_full"]}}}' >fpga.json
    invoke run-test src/top.sv tb_mc_server/ping
    invoke run-test src/top.sv tb_mc_server/probe
    grep -q 'Compilation cache hit' log
    grep -q '^W.*af_full' log
    invoke replay-test src/top.sv tb_mc_server/probe
    grep -q '^r[[:space:]][1-9][0-9]*.*tb_mc_server/probe' log
    if invoke replay-test src/top.sv tb_mc_server/water 2>/dev/null; then exit 1; fi
    echo '' >>src/mc_throw_rom.hex
    if invoke replay-test src/top.sv tb_mc_server/probe 2>/dev/null; then exit 1; fi
    cp -p tools/gen_world.py "$tmp/old.py"
    echo '# update' >>tools/gen_world.py
    touch -r "$tmp/old.py" tools/gen_world.py
    invoke assets src/top.sv
    grep -q 'world_r1_25565.hex.*STALE' log
    invoke run-test src/top.sv tb_mc_server/ping
    grep -q 'gen_world.py --radius' log
    grep -q 'Compilation cache hit' log
    cmp tb/tb_mc_server.sv "$MINEPGA/tb/tb_mc_server.sv"
    echo 'PASS  MinePGA scenario image reuse and replay at the recorded scenario start'
fi
