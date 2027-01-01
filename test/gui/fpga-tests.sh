#!/bin/sh
# Exercise the FPGA test runner without touching the user's build products.
# Pass the absolute path to gyr-fpga. Optional MINEPGA points to a source tree.
set -eu
worker=${1:?pass the path to the FPGA worker}
case $worker in /*) ;; *) worker=$PWD/$worker ;; esac
repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-benches.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir "two benches"
cd "two benches"
root=$(pwd)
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
echo 'module top; endmodule' >top.sv
mkdir rom
echo 2a >rom/input.hex
cat >tb_first.sv <<'SV'
module tb_first;
    logic [7:0] a [0:0];
    int param_value;
    initial begin
        $readmemh("rom/input.hex", a);
        if (a[0] !== 42) $fatal(1, "bad memory");
        if (!$value$plusargs("number=%d", param_value) || param_value != 12)
            $fatal(1, "bad runtime parameters");
        $dumpfile("tb.vcd");
        $dumpvars(0, param_value);
        #2 $finish;
    end
endmodule
SV
cat >tb_second.sv <<'SV'
module tb_second;
    logic [7:0] a [0:0];
    initial begin
        $readmemh("rom/input.hex", a);
        if (a[0] !== 42) $fatal(1, "bad memory");
        if (!$test$plusargs("overridden")) $fatal(1, "missing local arguments");
        $error("nonfatal simulation error");
        $finish;
    end
endmodule
SV
cat >fpga.json <<'JSON'
{
    "top": "top",
    "testbench": "tb_second",
    "plusargs": ["+number=12"],
    "testOptions": {
       "tb_first": {"stagedFiles": ["rom/input.hex"]},
       "tb_second": {"workingDirectory": ".", "plusargs": ["+overridden"]}
    }
}
JSON
invoke tests top.sv
test "$(grep -c '^T.*READY' log)" = 2
invoke simulate tb_first.sv
grep -q '^T.*tb_first.*PASS' log
test -s .gyr/fpga/tb_first.vcd
test ! -e tb.vcd
if invoke run-all top.sv 2>/dev/null; then exit 1; fi
grep -q '^T.*tb_second.*FAIL' log
grep -q 'nonfatal simulation error' log
sed '/nonfatal simulation error/d' tb_second.sv >fixed
mv fixed tb_second.sv
invoke run-failed top.sv
grep -q '^T.*tb_second.*PASS' log
if grep -q '^T.*tb_first.*RUN' log; then exit 1; fi
invoke run-failed top.sv
grep -q 'No failed tests' log
invoke tests top.sv
test "$(grep -c '^T.*PASS' log)" = 2
if invoke run-test top.sv ghost 2>/dev/null; then exit 1; fi
echo 'PASS  Test discovery, per-bench overrides, relative files, nonfatal errors and reruns'

# A stopped run must not become a failed bench on the next launch.
cat >tb_spin.sv <<'SV'
module tb_spin;
    initial forever #1;
endmodule
SV
if ! bounded 15 python3 - "$worker" <<'PY'
from pathlib import Path
import subprocess
import sys

root = Path.cwd()
with subprocess.Popen([sys.argv[1], "simulate", str(root), str(root / "tb_spin.sv")],
                      stdout=subprocess.PIPE, text=True) as p:
    try:
        for line in p.stdout:
            if "› vvp" in line:
                p.terminate()
                break
        out = p.communicate(timeout=6)[0]
        assert p.returncode and "STOPPED" in out
        assert "STOPPED" in (root / ".gyr/fpga/test-results.json").read_text()
    finally:
        if p.poll() is None:
            p.kill()
PY
then exit 1; fi
echo 'PASS  Interrupted tests are recorded as stopped'

if [ -n "${MINEPGA:-}" ]; then
    mkdir "$tmp/mine"
    cp -R "$MINEPGA/src" "$MINEPGA/tb" "$MINEPGA/constraints" "$MINEPGA/tools" "$tmp/mine/"
    cd "$tmp/mine"
    root=$(pwd)
    invoke tests src/top.sv
    grep -q '^T.*tb_mc_server/water' log
    grep -q '^T.*tb_mc_worldgen/queries' log
    invoke run-test src/top.sv tb_mc_server/ping
    grep -q '^T.*PASS.*tb_mc_server/ping' log
    grep -q '^T.*tb_mc_server.*PARTIAL' log
    test -s .gyr/fpga/tb_mc_server.vcd
    test -s .gyr/fpga/refs/world_r1_25565.hex
    test ! -e build
    invoke assets src/top.sv
    grep -q '^R.*world_r1_25565.hex.*READY' log
    touch tools/gen_world.py
    invoke assets src/top.sv
    grep -q '^R.*world_r1_25565.hex.*STALE' log
    cmp tb/tb_mc_server.sv "$MINEPGA/tb/tb_mc_server.sv"
    echo 'PASS  MinePGA scenario replay, waveform capture and asset freshness'

    # Verify regeneration in the private copy using only synthetic inputs.
    echo '{"minecraftJar":"my client.jar"}' >fpga.json
    echo fixture >"my client.jar"
    cat >tools/gen_mc_rom.py <<'PY'
import sys
from pathlib import Path
root = Path(__file__).resolve().parents[1]
assert Path(sys.argv[1]).read_text().strip() == "fixture"
(root / "src/mc_join_rom.hex").write_text("ab\n")
PY
    if invoke regen-rom src/top.sv 2>/dev/null; then exit 1; fi
    cmp src/mc_join_rom.hex "$MINEPGA/src/mc_join_rom.hex"
    cat >>tools/gen_mc_rom.py <<'PY'
for name in "mc_join_rom.svh mc_gen_rom.hex mc_gen_rom.svh mc_item.svh mc_throw_rom.hex mc_palette.svh mc_health.svh mc_health_rom.hex".split():
    (root / "src" / name).write_text("cd\n")
PY
    invoke regen-rom src/top.sv
    grep -q '^ab$' src/mc_join_rom.hex
    grep -q '^cd$' src/mc_health_rom.hex
    echo 'PASS  Missing ROM outputs cause no publication, complete ROM set replaces generated files'
fi
