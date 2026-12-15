#!/bin/sh
# A debugger stopping at a source line of the gate (docs/debug.md §10): the
# plan's "gdb stops at a source line in the ws2812 example on a breakpoint
# set by file and line" (std/drivers/ws2812/examples/two_cores.gyr), on the
# simulator (test/dap.sh does it through the fake probe).
# For the RP2040 and the RP2350:
#
#  1. the gate's part image and its simulator image are built; gyr
#     debug --dump reads each ELF file back and its checks pass (every
#     function's rows ascend and cover its code once);
#  2. gyr debug --dump --line gives the address of $LINE;
#  3. gyr sim --gdb serves the GDB protocol on a free port of localhost,
#     and test_rsp (test/unit/test_rsp.c), a scripted client, sets a
#     breakpoint at that address, continues, and checks the core stopped
#     there (then a step, memory, registers, kill);
#  4. with a real debugger on the machine — lldb (macOS has one), and
#     gdb-multiarch or arm-none-eabi-gdb (CI installs gdb-multiarch) — the
#     same in it: the ELF file loaded, the breakpoint set by FILE:LINE,
#     continue, and the stop reported at that line; lldb also reads a
#     register through the helper gyr debug generates. A debugger that
#     is absent, or that cannot run here, is skipped and said so.
#  5. two cores: in test/rp2350/two_cores a breakpoint in core 0's code
#     stops every core with thread 1 named, one in core 1's with thread 2,
#     whose registers and step are core 1's (docs/debug.md §9.1).
#
# usage: test/debug.sh GYR ROOT OUT   (OUT holds test_rsp)
# env: REQUIRE_GDB=1  no gdb is a failure, not a skip (CI's debuggers job)

set -u
gyr=$1
root=$(cd "$2" && pwd)
out=$3
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
case $out in /* | [A-Za-z]:/*) ;; *) out=$PWD/$out ;; esac
# The program and the line: the ws2812 example, the Phase 2 gate
# (docs/hw.md §14), and a line of core 0's animate task (the debugger
# shows core 0).
GATE=$root/std/drivers/ws2812/examples/two_cores.gyr LINE=two_cores.gyr:58
# the two-core rehearsal's lines: in core 0's animate task, in core 1's block
TWO0=main.gyr:77 TWO1=main.gyr:40
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-debug.XXXXXX") || exit 2
sim_pid=
trap '[ -n "$sim_pid" ] && kill "$sim_pid" 2>/dev/null; rm -rf "$tmp"' EXIT
# nothing below may hang the suite: bounded
. "$root/test/timeout.sh"
fail=0
say() { echo "debug.sh: $*"; }

# serve PART [PROG UNTIL]: gyr sim --gdb in the background (the gate for
# 10 s); sets port (empty on failure)
serve() {
	: >"$tmp/sim.err"
	(cd "$root/test" && exec "$gyr" sim "${2:-$GATE}" --target "$1" --gdb 0 --until "${3:-10s}") \
		>"$tmp/sim.out" 2>"$tmp/sim.err" </dev/null &
	sim_pid=$!
	port=
	for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do
		port=$(sed -n 's/^gdb: listening on localhost:\([0-9]*\)$/\1/p' "$tmp/sim.err")
		[ -n "$port" ] && return
		sleep 1
	done
	say "gyr sim --gdb did not start:"
	cat "$tmp/sim.err"
	fail=1
}

finish() {
	[ -n "$sim_pid" ] && { kill "$sim_pid" 2>/dev/null; wait "$sim_pid" 2>/dev/null; }
	sim_pid=
}

for part in rp2040 rp2350; do
	# 1. both images' ELF files read back with their checks passing
	for kind in part sim; do
		flag=
		[ $kind = sim ] && flag=--sim
		if ! (cd "$root/test" && "$gyr" build $flag "$GATE" --target $part -o "$tmp/$part-$kind.hex") \
			>"$tmp/build.out" 2>&1; then
			say "gyr build $flag $GATE --target $part failed:"
			cat "$tmp/build.out"
			fail=1
			continue
		fi
		(cd "$root/test" && "$gyr" debug --dump "$tmp/$part-$kind.elf") >"$tmp/dump.out" 2>&1
		if ! tail -n 1 "$tmp/dump.out" | grep -q '^check: ok, '; then
			say "$part ($kind image): the ELF file's checks fail:"
			grep '^check' "$tmp/dump.out" | head
			fail=1
		fi
	done
	# 2. the address of the line
	addr=$("$gyr" debug --dump "$tmp/$part-sim.elf" --line "$LINE" | sed -n '1s/^[^ ]* \(0x[0-9a-f]*\) in .*/\1/p')
	if [ -z "$addr" ]; then
		say "$part: no address for $LINE"
		fail=1
		continue
	fi
	# 3. the scripted client
	serve $part
	if [ -n "$port" ]; then
		if bounded 60 "$out/test_rsp" "$port" "$addr" >"$tmp/rsp.out" 2>&1; then
			say "$part: test_rsp stopped at $LINE ($addr) through gyr sim --gdb"
		else
			say "$part: test_rsp failed:"
			cat "$tmp/rsp.out"
			fail=1
		fi
	fi
	finish
	# 3b. gyr debug --sim itself, with a stand-in debugger: a script that
	# runs test_rsp against the port its init script names (the build, the
	# helper, the init script, the simulator's child and the debugger's)
	mkdir -p "$tmp/launch-$part"
	cat >"$tmp/launch-$part/fakegdb" <<'EOS'
#!/bin/sh
port=$(sed -n 's/^target extended-remote localhost:\([0-9]*\)$/\1/p' "$3")
exec "$RSP" "$port" "$ADDR"
EOS
	chmod +x "$tmp/launch-$part/fakegdb"
	if (cd "$tmp/launch-$part" && bounded 120 env RSP=$out/test_rsp ADDR=$addr \
		"$gyr" debug "$GATE" --target $part --sim --debugger ./fakegdb) \
		>"$tmp/launch.out" 2>&1 </dev/null &&
	   grep -q "^stopped at $addr" "$tmp/launch.out" && [ -s "$tmp/launch-$part/two_cores.elf" ] &&
	   grep -q '^define UART0_CR$' "$tmp/launch-$part/two_cores.regs.gdb" &&
	   grep -q '^file ./two_cores.elf$' "$tmp/launch-$part/two_cores.gdb"; then
		say "$part: gyr debug --sim ran its debugger on the simulator's server"
	else
		say "$part: gyr debug --sim failed:"
		cat "$tmp/launch.out"
		fail=1
	fi
	# 4. lldb, when it is there and runs
	if command -v lldb >/dev/null 2>&1 && lldb --version >/dev/null 2>&1; then
		(cd "$root/test" && "$gyr" debug --regs lldb "$GATE" --target $part UART0_CR) \
			>"$tmp/regs.lldb" 2>/dev/null
		serve $part
		if [ -n "$port" ]; then
			(cd "$root/test" && bounded 120 lldb --batch --no-lldbinit \
				-o "target create $tmp/$part-sim.elf" \
				-o "command source $tmp/regs.lldb" \
				-o "gdb-remote localhost:$port" \
				-o "breakpoint set --file ${LINE%:*} --line ${LINE#*:}" \
				-o "continue" -o "frame info" -o "UART0_CR" -o "kill") \
				>"$tmp/lldb.out" 2>&1 </dev/null
			if grep -q "stop reason = breakpoint 1" "$tmp/lldb.out" &&
			   grep -q "^frame #0: $addr .* at $LINE:" "$tmp/lldb.out" &&
			   grep -q "^0x400[0-9a-f]*30: 0x" "$tmp/lldb.out"; then
				say "$part: lldb stopped at $LINE ($addr) on gyr sim --gdb"
			elif grep -qi "error: .*\(connect\|process\|attach\)" "$tmp/lldb.out"; then
				say "$part: lldb cannot debug here (skipped):"
				grep -i "error" "$tmp/lldb.out" | head -3
			else
				say "$part: lldb did not stop at $LINE:"
				cat "$tmp/lldb.out"
				fail=1
			fi
		fi
		finish
	else
		say "$part: no lldb (skipped)"
	fi
	# 4. gdb, when it is there
	gdb=
	for c in ${GYR_GDB:-} gdb-multiarch arm-none-eabi-gdb; do
		command -v "$c" >/dev/null 2>&1 && { gdb=$c; break; }
	done
	if [ -n "$gdb" ]; then
		serve $part
		if [ -n "$port" ]; then
			(cd "$root/test" && bounded 120 "$gdb" -batch -nx \
				-ex "set confirm off" -ex "file $tmp/$part-sim.elf" \
				-ex "target remote localhost:$port" \
				-ex "break $LINE" -ex "continue" -ex 'info line *$pc' -ex "kill") \
				>"$tmp/gdb.out" 2>&1 </dev/null
			if grep -q "Line ${LINE#*:} of \".*${LINE%:*}\" starts at address $addr" "$tmp/gdb.out"; then
				say "$part: $gdb stopped at $LINE ($addr) on gyr sim --gdb"
			else
				say "$part: $gdb did not stop at $LINE:"
				cat "$tmp/gdb.out"
				fail=1
			fi
		fi
		finish
	elif [ "${REQUIRE_GDB:-0}" = 1 ]; then
		say "$part: no gdb (gdb-multiarch, arm-none-eabi-gdb), and REQUIRE_GDB=1"
		fail=1
	else
		say "$part: no gdb (gdb-multiarch, arm-none-eabi-gdb; skipped)"
	fi
done

# 5. Two cores (docs/debug.md §9.1): gyr sim --gdb shows a thread per core
# that runs. In the two-core rehearsal (test/rp2350/two_cores) a breakpoint
# at a line of core 0's animate task stops both cores with thread 1 named;
# one at a line of core 1's block stops both with thread 2 named, whose
# registers are core 1's (its pc at the line) and whose step is core 1's.
for part in rp2040 rp2350; do
	if ! "$gyr" build "$root/test/rp2350/two_cores" --sim --target $part -o "$tmp/two-$part.hex" \
		>"$tmp/build.out" 2>&1; then
		say "$part: the two-core rehearsal does not build:"
		cat "$tmp/build.out"
		fail=1
		continue
	fi
	for l in "$TWO0 0" "$TWO1 1"; do
		set -- $l
		a=$("$gyr" debug --dump "$tmp/two-$part.elf" --line "$1" | sed -n '1s/^[^ ]* \(0x[0-9a-f]*\) in .*/\1/p')
		# 40 ms of the RP2040, 104 ms of the RP2350 (it starts main 64 ms
		# later, its crystal's start-up, docs/hw.md §15.4)
		serve $part "$tmp/two-$part.hex" "$([ $part = rp2350 ] && echo 104ms || echo 40ms)"
		[ -n "$port" ] && [ -n "$a" ] || { say "$part: no server or no address for $1"; fail=1; finish; continue; }
		if bounded 60 "$out/test_rsp" "$port" "$a" $(($2 + 1)) >"$tmp/rsp.out" 2>&1; then
			say "$part: two cores: test_rsp stopped both cores at core $2's $1 ($a), thread $(($2 + 1))"
		else
			say "$part: two cores: test_rsp at core $2's $1 ($a):"
			cat "$tmp/rsp.out"
			fail=1
		fi
		finish
	done
done
exit "$fail"
