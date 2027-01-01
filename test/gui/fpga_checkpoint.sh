#!/bin/sh
# Live Icarus checkpoints, with the MinePGA milestones in a tiny stateful bench.
set -eu
worker=${1:?pass the bundled gyr-fpga worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-checkpoint.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
if [ -n "${MINEPGA:-}" ]; then
    MINEPGA=$(cd "$MINEPGA" && pwd)
    mkdir "$tmp/real"
    cp -pR "$MINEPGA/src" "$MINEPGA/tb" "$MINEPGA/tools" "$MINEPGA/constraints" "$tmp/real/"
fi
mkdir "$tmp/rtl project"
cd "$tmp/rtl project"
mkdir src tb tools constraints
for module in top mc_play mc_server mc_worldgen; do
    echo "module $module; endmodule" >"src/$module.sv"
done
touch constraints/primer25k.cst
for name in mc_join_rom.hex mc_join_rom.svh mc_gen_rom.hex mc_gen_rom.svh mc_item.svh \
            mc_throw_rom.hex mc_palette.svh mc_health.svh mc_health_rom.hex; do
    echo 00 >"src/$name"
done
echo 'import pathlib, sys; pathlib.Path(sys.argv[-1]).write_text("00")' >tools/gen_world.py
echo '{"testOptions":{"tb_mc_worldgen":{"debugSignals":["counter"],"simulationTimeout":20}}}' >fpga.json
cat >tb/tb_mc_worldgen.sv <<'SV'
`timescale 1ns/1ps
module tb_mc_worldgen;
  integer counter = 0;
  bit q_run;
  task run(input string path);
    #3 counter = counter + 1;
  endtask
  initial begin
    $dumpfile("live.vcd");
    $dumpvars(0, counter);
    $display("setup once");
    #1;
    run("build/world_r1_25565.hex");
    q_run = 1'b1;
    #5 counter = counter + 1;
    // Saved spot (0)
    #7 counter = counter + 1;
    // Far from the spawn
    #1 counter = counter + 1;
    // Walking:
    #1 counter = counter + 1;
    // Spot beyond
    if (counter != 5 || !q_run) $fatal(1, "state lost");
    $display("PASS: tb_mc_worldgen");
    $finish;
  end
endmodule
SV
cp tb/tb_mc_worldgen.sv "$tmp/original"
if ! bounded 60 python3 - "$worker" <<'PY'
from pathlib import Path
import json
import os
import select
import subprocess
import sys

root = Path.cwd()
source = root / "tb/tb_mc_worldgen.sv"
target = "tb_mc_worldgen/queries"

def session(phase, commands, stop=False, wait=False):
    with subprocess.Popen([sys.argv[1], "checkpoint", str(root), str(source), phase],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        log = b""
        try:
            for index, (expected, command) in enumerate(commands, 1):
                while log.count(b"k\tPAUSED\t") < index:
                    assert select.select([proc.stdout], [], [], 15)[0], log[-1000:]
                    chunk = os.read(proc.stdout.fileno(), 65536)
                    assert chunk, log[-1000:]
                    log += chunk
                pause = log.split(b"k\tPAUSED\t")[-1].splitlines()[0].decode()
                assert expected in pause and source.samefile(pause.split("\t")[1]), pause
                assert proc.poll() is None
                assert log.count(b"k\tRUNNING\t") == index - 1
                if command:
                    proc.stdin.write(command)
                    proc.stdin.flush()
            if stop:
                proc.terminate()
            if stop or wait:
                proc.wait(timeout=8)
            log += proc.communicate(timeout=10)[0]
            return proc.returncode, log.decode()
        finally:
            if proc.poll() is None:
                proc.kill()

first = "Alternate seed and 400 lookups · tick 4000 · counter=0x1"
second = "Saved spot · tick 9000 · counter=0x2"
status, text = session(target, [(first, b"next\n"), (second, b"continue\n")])
assert status == 0 and "1 test runs passed" in text, text[-1000:]
assert text.count("› vvp") == text.count("setup once") == 1
assert text.count("k\tPAUSED\t") == text.count("k\tRUNNING\t") == 2
assert text.count("GYR_START ") == 6 and "GYR_REACHED" not in text
trace = root / ".gyr/fpga/tb_mc_worldgen.vcd"
assert "#18000" in trace.read_text()
replay = subprocess.check_output([sys.argv[1], "replay-test", str(root), str(source), target],
                                 text=True, timeout=10)
assert "r\t4000\t" + target in replay
status, text = session("tb_mc_worldgen/spot", [(second, None)], stop=True)
assert status != 0 and "STOPPED" in text, text[-1000:]
assert "Compilation cache hit" in text
history = json.loads((root / ".gyr/fpga/test-results.json").read_text())
assert history["tb_mc_worldgen/spot"] == "STOPPED" and history[target] == "PASS", history
status, text = session(target, [(first, None)])
assert status != 0 and "Checkpoint input closed" in text, text[-1000:]
status, text = session(target, [(first, b"bad\n")])
assert status != 0 and "Expected next or continue" in text, text[-1000:]

# A successful recording with another simulator cannot skip the requested run.
status, text = session("tb_mc_worldgen", [("Default seed · tick 1000", b"continue\n")])
assert status == 0, text[-1000:]
manifest = root / ".gyr/fpga/tb_mc_worldgen.capture.json"
capture = json.loads(manifest.read_text())
assert capture["simulator"] == "iverilog"
capture["simulator"] = "verilator"
manifest.write_text(json.dumps(capture))
affected = subprocess.check_output([sys.argv[1], "run-affected", str(root), str(source)],
                                   text=True, timeout=10)
assert "› vvp" in affected and "1 test runs passed" in affected, affected[-1000:]
(root / "fpga.json").write_text('{"simulationTimeout":1}')
status, text = session("", [("Default seed · tick 1000", None)], wait=True)
assert status != 0 and "vvp exceeded 1 seconds" in text, text[-1000:]

if (root.parent / "real").exists():
    root = root.parent / "real"
    source = root / "tb/tb_mc_server.sv"
    status, text = session("tb_mc_server/ping", [
        ("Server list and ping · tick ", b"next\n"),
        ("Version probe · tick ", b"next\n"),
        ("Login, world and keep-alive · tick ", None),
    ], stop=True)
    assert status != 0 and "STOPPED" in text and "dut.cstate=0x" in text
    assert text.count("› vvp") == 1
    assert source.read_bytes() == (Path(os.environ["MINEPGA"]) / "tb" / source.name).read_bytes()
PY
then exit 1; fi
cmp "$tmp/original" tb/tb_mc_worldgen.sv
test ! -e live.vcd
echo 'PASS  Live Icarus checkpoints, retained state, replay, stop and closed input'
