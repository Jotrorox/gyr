#!/bin/sh
# mote flash --programmer cmsis-dap, mote debug's probe server and the USB
# CDC monitor end to end, against the fake probe and part of
# test/unit/fake_dap.h (`test_dap --serve`: a pseudo-terminal speaking
# CMSIS-DAP v1 reports, the part's machine from its manifest in the
# Cortex-M simulator behind it, its log UART on a second pty as the
# probe's CDC port) and a fake CDC port (`test_dap --cdc`), for the RP2040
# and the RP2350 (docs/flash.md §10.9, §11.4). The plan's Done items as
# far as no board is needed:
#
#  1. the gate, the ws2812 example (std/drivers/ws2812/examples/
#     two_cores.mt, docs/hw.md §14), flashed and verified through the
#     probe, and the image read back out of the part's flash and compared
#     byte for byte with mote build's;
#  2. flashed again: every sector already holds it, nothing is erased;
#  3. a wrong part refused before anything is written, both named;
#  4. --monitor after the flash printing frame logs from the part over the
#     probe's CDC port: the rehearsal's (test/rp2040/gate, MON below, a
#     frame every 2 ms on UART0), since the gate logs a frame every 16 ms
#     of the part's time and the fake under the sanitizers runs the part
#     some thousand times slower than real time;
#  5. faults on the way (WAIT, FAULT, a request never answered) survived;
#     a stuck flash bit caught by the verify; no probe; no SWD;
#  6. mote debug --gdb in front of the probe: test_rsp's breakpoint at a
#     line of the gate stops there (RSP -> DAP -> FPB -> the part), and
#     mote debug finding the probe itself (probe_target);
#  7. the CDC monitor alone: one byte at a time, a burst, and the port
#     going away and coming back, the decoder's output the same.
#
# usage: test/dap.sh MOTE ROOT OUT   (OUT holds test_dap and test_rsp)

set -u
mote=$1
root=$(cd "$2" && pwd)
out=$3
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
case $out in /*) ;; *) out=$PWD/$out ;; esac
# The program and the line: the ws2812 example, the Phase 2 gate, and a
# line of core 0's animate task (the probe's server shows core 0).
GATE=std/drivers/ws2812/examples/two_cores.mt LINE=two_cores.mt:58
MON=test/rp2040/gate
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-dap.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
# nothing below may hang the suite: bounded, reap
. "$root/test/timeout.sh"
fail=0
say() { echo "dap.sh: $*"; }
no() {
	say "$*"
	fail=1
}
export MOTE_DAP_TIMEOUT_MS=2000 MOTE_MONITOR_WAIT_MS=3000
mkdir -p "$tmp/nosys" "$tmp/nodev"
# no real probe or port is ever looked at
export MOTE_SYSFS="$tmp/nosys" MOTE_DEV="$tmp/nodev"
unset MOTE_PROBE MOTE_PORT

# fake PART ARGS...: the fake in the background; sets hid and cdc
fake() {
	fpart=$1
	shift
	rm -f "$tmp/fake.out"
	"$out/test_dap" --serve "$fpart" "$root/std" "$@" >"$tmp/fake.out" 2>"$tmp/fake.err" &
	fpid=$!
	n=0
	while [ "$(wc -l <"$tmp/fake.out" 2>/dev/null || echo 0)" -lt 2 ] && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	hid=$(sed -n 1p "$tmp/fake.out")
	cdc=$(sed -n 2p "$tmp/fake.out")
}

# done_fake: waits for the fake; frc is its exit code
done_fake() {
	n=0
	while kill -0 "$fpid" 2>/dev/null && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	kill "$fpid" 2>/dev/null
	wait "$fpid"
	frc=$?
	fpid=
}

flash() {
	(cd "$root" && bounded 120 "$mote" flash "$GATE" --programmer cmsis-dap --probe "$hid" "$@") \
		>"$tmp/out" 2>"$tmp/err" </dev/null
	rc=$?
}

for part in rp2040 rp2350; do
	other=rp2350
	[ $part = rp2350 ] && other=rp2040
	(cd "$root" && "$mote" build "$GATE" --target $part -o "$tmp/$part.bin") >/dev/null 2>&1 ||
		no "$part: mote build failed"

	# 1, 2: flash, verify, read back; then again
	fake $part --sessions 2 --dump "$tmp/$part.dump"
	flash --target $part -o "$tmp/$part.uf2"
	[ $rc -eq 0 ] || { no "$part: the flash failed:"; cat "$tmp/out" "$tmp/err"; }
	for line in "cmsis-dap: Raspberry Pi Debugprobe on Pico (CMSIS-DAP)" "cmsis-dap: the $part (DPIDR" \
		"reset and halted at its reset vector" "from the image" "erased and programmed" \
		"by reading them back" "the $part runs the image"; do
		grep -q "$line" "$tmp/out" || { no "$part: no '$line' in:"; cat "$tmp/out"; }
	done
	flash --target $part -o "$tmp/$part.uf2"
	[ $rc -eq 0 ] || { no "$part: the second flash failed:"; cat "$tmp/out" "$tmp/err"; }
	grep -q ": 0 differ from the image" "$tmp/out" || { no "$part: the second flash rewrote:"; cat "$tmp/out"; }
	grep -q "erased and programmed" "$tmp/out" && no "$part: the second flash erased"
	done_fake
	[ $frc -eq 0 ] || { no "$part: the fake saw the host go wrong:"; cat "$tmp/fake.err"; }
	size=$(wc -c <"$tmp/$part.bin" | tr -d ' ')
	dd if="$tmp/$part.dump" of="$tmp/$part.head" bs=1 count="$size" 2>/dev/null
	if cmp -s "$tmp/$part.bin" "$tmp/$part.head"; then
		say "$part: the gate flashed through the probe and read back out of the part's flash: $size bytes equal"
	else
		no "$part: the part's flash is not the image"
	fi

	# 3: the other part's image refused, nothing written
	fake $other --sessions 1 --dump "$tmp/wrong.dump"
	flash --target $part -o "$tmp/$part.uf2"
	done_fake
	[ $rc -ne 0 ] || no "$part: an image for the $part was not refused by the $other"
	grep -q "the probe finds the $other (DPIDR .*), but the image is for the $part (DPIDR .*); nothing was written" \
		"$tmp/err" || { no "$part: the refusal does not name both:"; cat "$tmp/err"; }
	[ -s "$tmp/wrong.dump" ] && no "$part: something was written to the $other"

	# 4: the frame logs over the probe's CDC port after the flash (MON's)
	fake $part --sessions 1 --linger 6000 --uart GPIO0 115200 --capture "$tmp/$part.capture"
	(cd "$root" && bounded 120 "$mote" flash "$MON" --programmer cmsis-dap --probe "$hid" --target $part \
		-o "$tmp/$part-mon.uf2" --monitor --port "$cdc" --until 2s) >"$tmp/out" 2>"$tmp/err" </dev/null
	rc=$?
	kill "$fpid" 2>/dev/null
	done_fake
	nf=$(grep -c -E '^[0-9]+\.[0-9]{6} info  frame [0-9]+: [0-9]+ pixels$' "$tmp/out")
	if [ $rc -eq 0 ] && [ "$nf" -ge 5 ]; then
		say "$part: --monitor printed $nf frame logs from the part over the probe's CDC port"
	else
		no "$part: --monitor printed $nf frame logs (exit $rc):"
		tail -n 20 "$tmp/out"
		cat "$tmp/err"
	fi

	# 5: faults: WAITs, a FAULT, a request never answered; a stuck bit; no SWD
	fake $part --sessions 1 --wait 2 --fault 1 --drop 200
	flash --target $part -o "$tmp/$part.uf2"
	done_fake
	[ $rc -eq 0 ] || { no "$part: the flash did not survive WAIT, FAULT and a lost answer:"; cat "$tmp/err"; }
	fake $part --sessions 1 --stuck 0x10000105
	flash --target $part -o "$tmp/$part.uf2"
	done_fake
	grep -q "verify failed at 0x10000105: wrote 0x" "$tmp/err" || { no "$part: no verify failure:"; cat "$tmp/out" "$tmp/err"; }
	fake $part --sessions 1 --caps 2
	flash --target $part -o "$tmp/$part.uf2"
	kill "$fpid" 2>/dev/null
	done_fake
	grep -q "has no SWD (its capabilities are 0x02)" "$tmp/err" || { no "$part: a probe without SWD:"; cat "$tmp/err"; }

	# 6: mote debug's gdb server in front of the probe, the part holding the gate
	addr=$("$mote" debug --dump "$tmp/$part.elf" --line "$LINE" | sed -n '1s/^[^ ]* \(0x[0-9a-f]*\) in .*/\1/p')
	fake $part --sessions 1 --preload "$tmp/$part.bin"
	"$mote" debug --gdb 0 --probe "$hid" >"$tmp/gdb.out" 2>"$tmp/gdb.err" </dev/null &
	gpid=$!
	port=
	for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
		port=$(sed -n 's/^gdb: listening on localhost:\([0-9]*\)$/\1/p' "$tmp/gdb.err")
		[ -n "$port" ] && break
		sleep 0.5
	done
	if [ -n "$port" ] && [ -n "$addr" ] && bounded 60 "$out/test_rsp" "$port" "$addr" >"$tmp/rsp.out" 2>&1; then
		say "$part: test_rsp stopped at $LINE ($addr) through mote debug's probe server"
	else
		no "$part: the probe's gdb server (port '$port', $LINE at '$addr'):"
		cat "$tmp/rsp.out" "$tmp/gdb.err" 2>/dev/null
	fi
	reap "$gpid" 30
	[ $? -ne 124 ] || no "$part: mote debug's probe server did not end with its session"
	done_fake
	# the probe's limits: every FPB comparator taken (4 on the M0+, 8 on
	# the M33), an interrupt during a continue, no memory, a detach
	ncomp=4
	[ $part = rp2350 ] && ncomp=8
	fake $part --sessions 1 --preload "$tmp/$part.bin"
	"$mote" debug --gdb 0 --probe "$hid" >"$tmp/gdb.out" 2>"$tmp/gdb.err" </dev/null &
	gpid=$!
	port=
	for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
		port=$(sed -n 's/^gdb: listening on localhost:\([0-9]*\)$/\1/p' "$tmp/gdb.err")
		[ -n "$port" ] && break
		sleep 0.5
	done
	if [ -n "$port" ] && bounded 60 "$out/test_dap" --rsp "$port" $ncomp >"$tmp/rsp.out" 2>&1; then
		say "$part: the probe's server refused a breakpoint past its $ncomp comparators, stopped on an interrupt, detached"
	else
		no "$part: the probe's limits through its gdb server:"
		cat "$tmp/rsp.out" "$tmp/gdb.err" 2>/dev/null
	fi
	reap "$gpid" 30
	[ $? -ne 124 ] || no "$part: mote debug's probe server did not end with its session"
	done_fake
	# mote debug finding the probe itself, with a stand-in debugger
	mkdir -p "$tmp/launch-$part"
	cat >"$tmp/launch-$part/fakegdb" <<'EOS'
#!/bin/sh
port=$(sed -n 's/^target extended-remote localhost:\([0-9]*\)$/\1/p' "$3")
exec "$RSP" "$port" "$ADDR"
EOS
	chmod +x "$tmp/launch-$part/fakegdb"
	fake $part --sessions 1 --preload "$tmp/$part.bin"
	if (cd "$tmp/launch-$part" && bounded 120 env MOTE_PROBE=$hid RSP=$out/test_rsp ADDR=$addr \
		"$mote" debug "$root/$GATE" --target $part --debugger ./fakegdb) >"$tmp/launch.out" 2>&1 </dev/null &&
	   grep -q "^stopped at $addr" "$tmp/launch.out" &&
	   grep -q "^# the target: the CMSIS-DAP probe, behind mote's gdb server$" "$tmp/launch-$part/two_cores.gdb"; then
		say "$part: mote debug found the probe and ran its debugger on the probe's server"
	else
		no "$part: mote debug through the probe:"
		cat "$tmp/launch.out"
	fi
	done_fake
done

# 7: the CDC monitor alone, on a fake ttyACM0 under MOTE_DEV
cap=$tmp/rp2040.capture
fmt=$tmp/rp2040-mon.fmt
"$mote" flash --monitor "$fmt" --port "$cap" --baud 115200 2>/dev/null | grep -v '^#' | cut -d' ' -f2- >"$tmp/want"
nw=$(grep -c 'frame' "$tmp/want")
[ "$nw" -ge 5 ] || no "the capture holds $nw frame logs"
for mode in bytes burst reenum; do
	dev=$tmp/dev-$mode
	mkdir -p "$dev"
	"$out/test_dap" --cdc "$dev/ttyACM0" "$cap" $mode "$tmp/mon-$mode.out" 2>"$tmp/cdc.err" &
	cpid=$!
	n=0
	while [ ! -h "$dev/ttyACM0" ] && [ $n -lt 50 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	# the monitor ends when the port goes for good, not on the clock: the
	# fake closes it once every byte is read (bytes, burst: at once;
	# reenum: after 3 s without it), so a loaded machine changes nothing
	wait=0
	[ "$mode" = reenum ] && wait=3000
	bounded 60 env MOTE_DEV=$dev MOTE_MONITOR_WAIT_MS=$wait "$mote" flash --monitor "$fmt" --until 40s \
		>"$tmp/mon-$mode.out" 2>"$tmp/mon.err" </dev/null
	reap "$cpid" 30 || no "$mode: the fake CDC port failed (exit $?)"
	grep -v '^#' "$tmp/mon-$mode.out" | cut -d' ' -f2- >"$tmp/got"
	case $mode in
	reenum)
		grep -q "ttyACM0 went away at" "$tmp/mon-$mode.out" && grep -q "ttyACM0 is back at" "$tmp/mon-$mode.out" ||
			{ no "reenum: the monitor did not follow the port:"; cat "$tmp/mon-$mode.out" "$tmp/mon.err"; }
		# every frame log printed is one of the capture's, and at most two
		# (the record cut by the gap, one read across it) are missing
		ng=$(grep -c 'frame' "$tmp/got")
		grep 'frame' "$tmp/got" | while read -r l; do grep -qxF "$l" "$tmp/want" || echo "$l"; done >"$tmp/extra"
		if [ "$ng" -ge $((nw - 2)) ] && [ ! -s "$tmp/extra" ]; then
			say "reenum: the port went away and came back; $ng of $nw frame logs, none wrong"
		else
			no "reenum: $ng of $nw frame logs, wrong ones:"
			cat "$tmp/extra" "$tmp/mon-$mode.out"
		fi
		;;
	*)
		if cmp -s "$tmp/want" "$tmp/got"; then
			say "$mode: the monitor over the fake ttyACM0 decoded the capture exactly"
		else
			no "$mode: the monitor's lines differ from the capture's:"
			diff "$tmp/want" "$tmp/got" | head -20
			cat "$tmp/mon.err"
		fi
		;;
	esac
done

# no probe: none in sysfs; and off Linux without --probe
(cd "$root" && "$mote" flash "$GATE" --programmer cmsis-dap -o "$tmp/x.uf2") >"$tmp/out" 2>"$tmp/err"
if [ "$(uname)" = Linux ]; then
	grep -q "no CMSIS-DAP probe in /sys/class/hidraw" "$tmp/err" || { no "no probe:"; cat "$tmp/err"; }
fi
(cd "$root" && MOTE_SYSFS= "$mote" flash "$GATE" --programmer cmsis-dap -o "$tmp/x.uf2") >"$tmp/out" 2>"$tmp/err"
if [ "$(uname)" != Linux ]; then
	grep -q "on Linux only in this phase" "$tmp/err" || { no "off Linux:"; cat "$tmp/err"; }
fi

exit "$fail"
