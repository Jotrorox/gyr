#!/bin/sh
# The RP2350 in RISC-V mode (Phase 3 tasks 49 and 50; docs/hw.md §17,
# docs/manifest.md §24.10): what needs more than a golden case.
#
#   1. Phase 1's programs of test/rp2040 (but hook.gyr, whose script names
#      RP2040 addresses) built with --target rp2350-riscv and run by their
#      own .run.sim on the two Hazard3 cores' machine, expectations
#      unchanged: the shared HAL on the RV32 backend;
#   2. the gate's four programs for the Hazard3 cores (bench/gates.txt's
#      RISC-V lines, the concept's RP2350 column: 400, 900, 3072, 4096
#      bytes): their flash in test/rp2350_riscv/sizes.txt (UPDATE=1
#      rewrites it), each at most its line, which is where bench/size.sh
#      takes bench/sizes.md's RISC-V column from;
#   3. the Phase 2 gate, std/drivers/ws2812/examples/two_cores.gyr, on the
#      Hazard3 cores as test/drivers/ws2812/run.sh checks the Arm build:
#      built as a UF2 file (family 0xe48bff5a), booted from it through its
#      IMAGE_DEF's entry point, core 1 launched by the FIFO handshake on the
#      second Hazard3 core, "Gyr\n" echoed on UART0, frame 0 the rainbow
#      and every time inside the WS2812 datasheet's windows, the frame log
#      on UART1 in order, the VCD summarised by vcd.awk equal to the
#      committed test/hw/rp2350-riscv/ws2812.vcd.txt, and `gyr sim --log`
#      of 200 ms through check_ws2812.sh; the same with an executor on core
#      1 (its interrupts on its own Xh3irq, asleep at least 90 %);
#   4. the three tasks and two ISRs (test/exec/full/three) profiled on the
#      Hazard3 cores, and its idle test asleep more than 99 %;
#   5. the CH32V003-shaped E subset (rv32e: 16 registers, no M, 16 KB of
#      flash and 2 KB of RAM, one core, the micro executor): the same
#      programs where they apply, sizes only (test/rp2350_riscv/sizes.txt),
#      each run in the simulator: blink (the RP2040's, whose registers the
#      test part has, by its own script), the echo on the micro executor
#      (the part's default: it has no data stacks), the three tasks on the
#      full executor; the two-core gate is refused (it needs the cpu
#      engine's RV32 code and two cores, neither of which the part has);
# The Phase 2 hardware scripts take the RISC-V part in their dry runs in
# test/hw_pico.sh (pico.sh --dry-run rp2350-riscv: blink by copy, the echo
# over a pseudo-terminal, the gate) and test/uf2.sh (blink.sh on a fake
# drive).
#
# usage: sh test/rp2350_riscv/run.sh GYR ROOT
set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/rp2350_riscv
tmp=$(mktemp -d "${TMPDIR:-/tmp}/rp2350-riscv.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM
part=rp2350-riscv
fail=0
ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; [ -f "$tmp/out" ] && sed 's/^/      /' "$tmp/out" | head -n 20; fail=1; }
lim() { awk -v n="$1" '$1 == n { print $2 }' "$root/bench/gates.txt"; }
# same NEW COMMITTED NAME: NEW equals COMMITTED (UPDATE=1 rewrites it)
same() {
	if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$1" "$2"; then
		cp "$1" "$2"
		echo "UPDATED ${2#"$root"/}"
	fi
	if cmp -s "$1" "$2"; then
		ok "$3"
	else
		diff "$2" "$1" >"$tmp/out" 2>&1
		bad "$3: differs from ${2#"$root"/} (UPDATE=1 rewrites it)"
	fi
}

# SCRIPT moved 63.168 ms later into $tmp: the RP2350 starts main that much
# later than the scripts assume (its crystal's 64 ms start-up, docs/hw.md
# §15.4; test/sim_shift.sh)
late() {
	sh "$root/test/sim_shift.sh" 63168 <"$1" >"$tmp/late.${1##*/}"
	echo "$tmp/late.${1##*/}"
}

# 1. test/rp2040's programs on the Hazard3 cores.
n=0 nfail=0
cd "$root/test/rp2040" || exit 2
for s in *.run.sim; do
	p=${s%.run.sim}
	[ "$p" = hook ] && continue
	n=$((n + 1))
	"$gyr" sim "$p.gyr" "$(late "$s")" --target "$part" >"$tmp/out" 2>&1
	rc=$?
	if [ "$rc" -ne 0 ] || ! grep -q '^expect .* met$' "$tmp/out"; then
		bad "$p.gyr with $s on the $part (exit $rc)"
		nfail=$((nfail + 1))
	fi
done
[ "$nfail" -eq 0 ] && ok "test/rp2040's $n programs run on the $part with their scripts, expectations unchanged but 63.168 ms later"
rm -f "$tmp/out"

# size NAME PROG PART [ARGS]: PROG's flash for PART, appended to sizes.new
size() {
	name=$1 prog=$2 tp=$3
	shift 3
	if ! (cd "$tmp" && "$gyr" size "$prog" --target "$tp" "$@") >"$tmp/size.txt" 2>&1; then
		cp "$tmp/size.txt" "$tmp/out"
		bad "$name does not build for the $tp"
		return 1
	fi
	b=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/size.txt")
	printf '%-10s %-14s %6s  %s\n' "$name" "$tp" "$b" "${prog#"$root"/}" >>"$tmp/sizes.new"
	return 0
}

# 2. The gate's four programs on the Hazard3 cores, against the RISC-V
#    lines of bench/gates.txt.
cd "$root" || exit 2
: >"$tmp/sizes.new"
echo "# test/rp2350_riscv/sizes.txt: flash bytes (gyr size) of the gate's programs on the RP2350's Hazard3 cores and on the rv32e test part (sh test/rp2350_riscv/run.sh; UPDATE=1 rewrites it)" >>"$tmp/sizes.new"
for row in "blink rv_blink test/hw/rp2350-riscv/blink" "echo rv_echo test/hw/echo" \
	"three rv_three test/exec/full/three/three.gyr" "gate rv_gate std/drivers/ws2812/examples/two_cores.gyr"; do
	set -- $row
	size "$1" "$root/$3" "$part" || continue
	l=$(lim "$2")
	if [ -n "$l" ] && [ "$b" -le "$l" ]; then
		ok "$1 on the $part: $b bytes, at most $l"
	else
		cp "$tmp/size.txt" "$tmp/out"
		bad "$1 on the $part: $b bytes, over bench/gates.txt's $2 line (${l:-none})"
	fi
done

# 3. The Phase 2 gate on the Hazard3 cores.
ex=$root/std/drivers/ws2812/examples/two_cores.gyr
printf 'until 70ms\nat 20ms: uart GPIO1 115200 "Gyr\\n"\nuart GPIO0 115200\nws2812 GPIO16\nexpect uart GPIO0 "Gyr\\n"\nexpect ws2812 GPIO16 timing\nexpect ws2812 GPIO16 frame 0 "ff0000 cf3000 9f6000 6f9000 3fc000 0ff000 00de21 00ae51 007e81 004eb1 001ee1 1200ed 4200bd 72008d a2005d d2002d"\n' >"$tmp/gate0.sim"
late "$tmp/gate0.sim" >/dev/null
cp "$tmp/late.gate0.sim" "$tmp/gate.sim"
if (cd "$tmp" && "$gyr" build "$ex" --target "$part" -o "$tmp/gate.uf2") >"$tmp/build.txt" 2>&1 &&
	"$gyr" flash --dry-run "$tmp/gate.uf2" --target "$part" --drive "$root/test/flash/rp2350drive" >"$tmp/flash.txt" 2>&1 &&
	grep -q "family 0xe48bff5a ($part)" "$tmp/flash.txt"; then
	cores=$(awk '$1 == "core" { printf "%score %s %s", s, $2, $4; s = ", " } $1 == "shared" { printf ", shared %s", $3 }' "$tmp/build.txt")
	ok "the gate as gate.uf2, read back with the RISC-V family ($cores)"
else
	cat "$tmp/build.txt" "$tmp/flash.txt" >"$tmp/out" 2>/dev/null
	bad "the gate's UF2 file for the $part"
fi
"$gyr" sim "$tmp/gate.uf2" "$tmp/gate.sim" --vcd "$tmp/gate.vcd" >"$tmp/sim.txt" 2>&1
rc=$?
cp "$tmp/sim.txt" "$tmp/out"
if [ "$rc" -eq 0 ] && grep -q '^expect    3 met$' "$tmp/sim.txt" &&
	grep -q "^boot      the boot ROM's start: the IMAGE_DEF at 0x100000.. of a RISC-V image, entered at 0x10000000" "$tmp/sim.txt" &&
	grep -q '^sio       core 1 launched' "$tmp/sim.txt" && grep -q '^core 1    [1-9]' "$tmp/sim.txt"; then
	ok "gate.uf2 booted through its IMAGE_DEF, core 1 launched on the second Hazard3 core, the echo and frame 0 decoded, every time in its window"
else
	bad "gate.uf2's run on the $part"
fi
if awk 'BEGIN { k = 0 } $1 == "log" && $3 == "info" && $4 == "frame" { if ($5 != k) exit 1; k++ } END { exit k < 4 }' \
	"$tmp/sim.txt"; then
	ok "the frame log on UART1 (GPIO4): frames 0 to $(grep -c '^log .* frame ' "$tmp/sim.txt" | awk '{ print $1 - 1 }'), in order"
else
	bad "the gate's frame log on the $part"
fi
{
	echo "# test/hw/$part/ws2812.vcd.txt: the simulator's evidence for the gate on the Hazard3 cores (docs/hw.md §17), not a board's:"
	echo "# std/drivers/ws2812/examples/two_cores.gyr built for the $part as a UF2 file, booted from it and run for 70 ms;"
	echo "# GPIO16 of its VCD summarised by test/drivers/ws2812/vcd.awk (test/rp2350_riscv/run.sh; UPDATE=1 rewrites it)"
	awk -v sig=GPIO16 -v rainbow=1 -f "$root/test/drivers/ws2812/vcd.awk" "$tmp/gate.vcd"
} >"$tmp/vcd.txt" 2>&1 || { cp "$tmp/vcd.txt" "$tmp/out"; bad "vcd.awk over the gate's VCD"; }
same "$tmp/vcd.txt" "$root/test/hw/$part/ws2812.vcd.txt" "the gate's WS2812 timing over the VCD"
if (cd "$tmp" && "$gyr" sim "$ex" --target "$part" --until 263168us --log "$tmp/frames.log") >/dev/null 2>&1 &&
	sh "$root/test/hw/check_ws2812.sh" -P "$part" -m 0.15 "$tmp/frames.log" >"$tmp/out" 2>&1; then
	ok "gyr sim --log of 200 ms passes check_ws2812.sh -P $part ($(sed -n 's/^period    \([0-9.]*\) ms.*/\1 ms a frame/p' "$tmp/out"))"
else
	bad "check_ws2812.sh on the $part's simulated frame log"
fi
asy=$root/test/drivers/ws2812/async/two_cores_async.gyr
if (cd "$tmp" && "$gyr" build "$asy" --target "$part" -o "$tmp/async.uf2") >"$tmp/build.txt" 2>&1; then
	n=$(awk 'NR == 1 && $1 == "flash" { print $2 }' "$tmp/build.txt")
	"$gyr" sim "$tmp/async.uf2" "$tmp/gate.sim" >"$tmp/sim.txt" 2>&1
	rc=$?
	cp "$tmp/sim.txt" "$tmp/out"
	if [ "$rc" -eq 0 ] && grep -q '^expect    3 met$' "$tmp/sim.txt" &&
		awk 'BEGIN { k = 0 } $1 == "log" && $3 == "info" && $4 == "frame" { if ($5 != k) exit 1; k++ } END { exit k < 4 }' "$tmp/sim.txt" &&
		awk -v n="$n" '
		$1 == "time" { total = $2 }
		$1 == "core" && $2 == "1" { asleep1 = $5 }
		$1 == "trap" && $2 == "core" && $3 == "1:" { traps = $4 }
		$1 == "sio" && $3 == "1" && $4 == "launched" { launch = $6 }
		END {
			c = total - launch
			printf "ok    the gate with an executor on core 1: %d bytes; the echo, frame 0, the frame log; core 1 took %d interrupts on its own Xh3irq and slept %.1f %% of the cycles after its launch\n", n, traps, 100 * asleep1 / c
			exit asleep1 / c < 0.9 || traps < 1
		}' "$tmp/sim.txt"; then
		:
	else
		bad "the gate with an executor on core 1 on the $part"
	fi
else
	cp "$tmp/build.txt" "$tmp/out"
	bad "the gate with an executor on core 1 does not build for the $part"
fi

# 4. The three tasks and two ISRs, and the idle test.
cd "$root/test/exec/full/three" || exit 2
if "$gyr" sim three.gyr "$(late three.run.sim)" --profile --target "$part" >"$tmp/out" 2>&1 && grep -q '^expect .* met$' "$tmp/out" &&
	grep -q '^timing .* 0 differ; .* 0 outside$' "$tmp/out"; then
	ok "three.gyr on the $part: its script's expectations, every function within gyr timing (--profile)"
else
	bad "three.gyr on the $part"
fi
"$gyr" sim idle.gyr "$(late idle.run.sim)" --target "$part" >"$tmp/idle.txt" 2>&1
cp "$tmp/idle.txt" "$tmp/out"
if grep -q '^expect .* met$' "$tmp/idle.txt" && awk '$1 == "time" {
		for (i = 1; i <= NF; i++) if ($i == "asleep") a = $(i - 1)
		t = $2
	} END { if (!t || a * 100 <= t * 99) exit 1; printf "ok    idle.gyr on the %s: asleep %.3f %% of %d cycles\n", "'"$part"'", a * 100 / t, t }' "$tmp/idle.txt"; then
	:
else
	bad "idle.gyr on the $part: not asleep above 99 %"
fi

# 5. The E subset: sizes and simulator runs.
cd "$root" || exit 2
if size blink "$root/test/hw/rp2040/blink" rv32e &&
	(cd "$root/test/hw/rp2040/blink" && "$gyr" sim src/main.gyr blink.run.sim --target rv32e) >"$tmp/out" 2>&1 &&
	grep -q '^expect .* met$' "$tmp/out"; then
	ok "blink on the rv32e: $b bytes, test/hw/rp2040/blink's script's expectations"
else
	bad "blink on the rv32e"
fi
printf 'until 30ms\nat 10ms: uart GPIO1 115200 "Gyr\\n"\nuart GPIO0 115200\nexpect uart GPIO0 "Gyr\\n"\n' >"$tmp/echo.sim"
if size echo "$root/test/hw/echo" rv32e --exec micro &&
	(cd "$root/test/hw/echo" && "$gyr" sim src/main.gyr "$tmp/echo.sim" --target rv32e --exec micro) >"$tmp/out" 2>&1 &&
	grep -q '^expect    1 met$' "$tmp/out"; then
	ok "the echo on the rv32e (micro executor): $b bytes, \"Gyr\\n\" echoed"
else
	bad "the echo on the rv32e"
fi
if size three "$root/test/exec/full/three/three.gyr" rv32e --exec full &&
	(cd "$root/test/exec/full/three" && "$gyr" sim three.gyr three.run.sim --target rv32e --exec full) >"$tmp/out" 2>&1 &&
	grep -q '^expect .* met$' "$tmp/out"; then
	ok "three.gyr on the rv32e (the full executor, as on the RP2350): $b bytes, its script's expectations"
else
	bad "three.gyr on the rv32e"
fi
if (cd "$tmp" && "$gyr" check "$ex" --target rv32e) >"$tmp/out" 2>&1; then
	bad "the two-core gate checks on the one-core rv32e"
else
	ok "the two-core gate is refused on the rv32e: $(grep -m 1 'error:' "$tmp/out" | sed 's/.*error: //')"
	rm -f "$tmp/out"
fi
same "$tmp/sizes.new" "$dir/sizes.txt" "the sizes of the gate's programs on the $part and the rv32e"

[ "$fail" -eq 0 ] || exit 1
echo "run.sh: the RP2350's Hazard3 cores hold their lines"
