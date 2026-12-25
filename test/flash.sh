#!/bin/sh
# gyr flash's micronucleus path against a fake avrdude (docs/flash.md
# §4, §8): AVRDUDE names a script that records its arguments, so the exact
# command line gyr hands over is pinned without a board. Also: avrdude
# failing, avrdude missing, the monitor reading a FIFO and an image's
# record; and the whole STK500v1 command against the fake ArduinoISP of
# test/unit/test_flash.c (`test_flash --serve`) on a pseudo-terminal.
#
# usage: test/flash.sh GYR ROOT TEST_FLASH

set -u
gyr=$1
root=$2
serve=$3
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-flash.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
# nothing below may hang the suite: bounded, reap
. "$root/test/timeout.sh"
fail=0
no() {
	echo "flash.sh: $*"
	fail=1
}

cat >"$tmp/avrdude" <<'FAKE'
#!/bin/sh
{ printf '%s\n' "$0"; for a in "$@"; do printf '%s\n' "$a"; done; } >"$FAKE_ARGV"
exit "${FAKE_EXIT:-0}"
FAKE
chmod +x "$tmp/avrdude"

# 1. The image goes to avrdude with this command line, and nothing else.
cd "$tmp" || exit 2
if ! FAKE_ARGV="$tmp/argv" AVRDUDE="$tmp/avrdude" "$gyr" flash "$root/test/hw/attiny85/blink" \
	>"$tmp/out" 2>"$tmp/err"; then
	no "flash with the fake avrdude failed:"
	cat "$tmp/out" "$tmp/err"
fi
cat >"$tmp/want" <<WANT
$tmp/avrdude
-c
micronucleus
-p
attiny85
-V
-x
wait=60
-U
flash:w:blink.hex:i
WANT
cmp -s "$tmp/want" "$tmp/argv" || { no "avrdude's arguments differ:"; diff "$tmp/want" "$tmp/argv"; }
[ -s "$tmp/blink.hex" ] || no "no blink.hex written"
"$gyr" build "$root/test/hw/attiny85/blink" -o "$tmp/again.hex" >/dev/null 2>&1
cmp -s "$tmp/blink.hex" "$tmp/again.hex" || no "the flashed image is not gyr build's"
grep -q "not verified" "$tmp/out" || no "the output does not say the image is not verified"

# 2. avrdude failing is gyr failing, with its exit status.
if FAKE_ARGV="$tmp/argv2" FAKE_EXIT=3 AVRDUDE="$tmp/avrdude" "$gyr" flash \
	"$root/test/hw/attiny85/blink" >"$tmp/out" 2>"$tmp/err"; then
	no "a failing avrdude did not fail gyr flash"
fi
grep -q "failed (exit 3)" "$tmp/err" || { no "no exit status in:"; cat "$tmp/err"; }

# 3. No avrdude at all.
if AVRDUDE="$tmp/none/avrdude" "$gyr" flash "$root/test/hw/attiny85/blink" \
	>"$tmp/out" 2>"$tmp/err"; then
	no "a missing avrdude did not fail gyr flash"
fi
grep -q "cannot run $tmp/none/avrdude" "$tmp/err" || { no "no 'cannot run' in:"; cat "$tmp/err"; }

# 4. The monitor on a FIFO: host times, so only the lines are counted.
mkfifo "$tmp/port" || exit 2
cat "$root/test/fmt/hello.sim-capture" >"$tmp/port" &
cpid=$!
bounded 60 "$gyr" flash --target attiny85 --dry-run --monitor --port "$tmp/port" \
	"$root/test/fmt/monitor.gyr" >"$tmp/out" 2>"$tmp/err" || no "the monitor on a FIFO failed (exit $?)"
# a gyr that never opened the FIFO leaves the writer blocked in its open
reap "$cpid" 5 || no "the FIFO's writer was left blocked: gyr did not read the FIFO"
n=$(grep -c -E '^[0-9]+\.[0-9]{6} (info|warn|error|debug) ' "$tmp/out")
[ "$n" -eq 4 ] || { no "the monitor printed $n records from the FIFO, not 4:"; cat "$tmp/out" "$tmp/err"; }
grep -q "times are the host's" "$tmp/out" || no "a FIFO is not timed by the host"

# 5. The monitor with an image: its record (log16.fmt beside log16.hex)
#    gives the baud, 115200.
"$gyr" flash --monitor "$root/test/fmt/record/log16.hex" --port "$root/test/fmt/hello.sim-capture" \
	>"$tmp/out" 2>"$tmp/err"
grep -q "at 115200 baud, log table .*log16.fmt" "$tmp/out" || { no "the record's baud is not used:"; cat "$tmp/out" "$tmp/err"; }

# 5a. The monitor with the record itself, PROG.fmt: read as given, not as
#     PROG.fmt.fmt (docs/flash.md §1).
"$gyr" flash --monitor "$root/test/fmt/record/log16.fmt" --port "$root/test/fmt/hello.sim-capture" \
	>"$tmp/out" 2>"$tmp/err"
grep -q "at 115200 baud, log table .*log16.fmt" "$tmp/out" || { no "the monitor does not read a .fmt given to it:"; cat "$tmp/out" "$tmp/err"; }

# An image that sends frames without a logger retains its UART. Replay
# its raw stream through the monitor. Capture times omit inter-byte gaps.
"$gyr" build --target attiny85 "$root/test/fmt/frames.gyr" -o frames.hex >out 2>err &&
	"$gyr" sim --target attiny85 --frames --until 45ms --log frames.log \
		--capture frames.raw frames.hex >out 2>err &&
	"$gyr" flash --dry-run --monitor --frames --port frames.raw frames.fmt >replay 2>err ||
	{ no "frame capture or replay failed:"; cat out err; }
grep -q 'UART PB2 at 9600 baud decoded as gyr flash --monitor --frames' frames.log &&
	grep -q '^# 2 frames, 6 bytes dropped; end of the run$' frames.log &&
	grep -q 'at 9600 baud, frames' replay || no "wrong UART or frame counts"
sed -n 's/^log       //p' "$root/test/fmt/frames.run.expected" >want
grep -v '^#' frames.log >actual
cmp -s want actual || { no "frame log differs from the source run:"; diff want actual; }
sed 's/^[^ ]* //' want >payloads
sed '/^#/d; s/^[^ ]* //' replay >received
cmp -s payloads received || { no "frame replay differs:"; diff payloads received; }

# A prebuilt Cortex-M image can also write a log using a scripted UART.
"$gyr" sim --target rp2040 --frames --log echo.log "$root/test/sim/rp2/uart.hex" \
	"$root/test/sim/rp2/frames.sim" >out 2>err &&
	grep -q 'uart.hex, .*UART GPIO0 at 115200 baud' echo.log &&
	grep -q '^# 1 frame, 0 bytes dropped; end of the run$' echo.log ||
	{ no "RP2040 frame log failed:"; cat out err; }

# 5b. The driver's example flashes the same way: its examples/gyr.toml is
# the Digispark's (micronucleus at 0x1780, 16.5 MHz; docs/drivers.md §5).
if ! "$gyr" flash "$root/std/drivers/aht20/examples/log_temp.gyr" --dry-run -o "$tmp/lt.hex" \
	>"$tmp/out" 2>"$tmp/err"; then
	no "the log_temp dry run failed:"
	cat "$tmp/out" "$tmp/err"
fi
grep -q "would run: avrdude -c micronucleus -p attiny85 -V -x wait=60 -U flash:w:$tmp/lt.hex:i" "$tmp/out" ||
	{ no "log_temp's dry run does not name the micronucleus command:"; cat "$tmp/out"; }
grep -q "below the bootloader at 0x1780" "$tmp/out" || no "log_temp's dry run does not check the bootloader"

# 6. STK500v1 end to end: gyr flash --programmer stk500v1 --port PTY, the
#    fake ArduinoISP behind the pty (GYR_STK500_SETTLE_MS=0: it needs no
#    time to start). A good flash and verify; then a 328P's signature,
#    refused with both names (the found part named from std's manifests).

stk() {
	rm -f "$tmp/pty"
	"$serve" --serve "$1" >"$tmp/pty" &
	spid=$!
	n=0
	while [ ! -s "$tmp/pty" ] && [ "$n" -lt 10 ]; do sleep 1; n=$((n + 1)); done
	pty=$(cat "$tmp/pty")
	if [ -z "$pty" ]; then
		no "the fake ArduinoISP did not publish its port"
		reap "$spid" 1
		exit 1
	fi
	# On the second run keep a slave open past the final reply.
	if [ "$1" = 328p ]; then exec 8<>"$pty"; fi
	bounded 60 env GYR_STK500_SETTLE_MS=0 "$gyr" flash "$root/test/hw/attiny85/blink" --programmer stk500v1 \
		--port "$pty" >"$tmp/out" 2>"$tmp/err"
	rc=$?
	if [ "$1" = 328p ]; then
		kill -0 "$spid" 2>/dev/null || no "the fake ArduinoISP closed before the client disconnected"
		exec 8>&-
	fi
	reap "$spid" 10
	src=$?
}
stk good
[ "$rc" -eq 0 ] || { no "the STK500v1 flash failed:"; cat "$tmp/out" "$tmp/err"; }
[ "$src" -eq 0 ] || no "the fake ArduinoISP did not see LEAVE_PROGMODE (exit $src)"
for line in "signature 1E 93 0B: the attiny85" "wrote 26 bytes in 1 page of 64" "verified 26 bytes"; do
	grep -q "$line" "$tmp/out" || { no "no '$line' in:"; cat "$tmp/out"; }
done
stk 328p
[ "$src" -eq 0 ] || no "the fake 328P did not finish cleanly (exit $src)"
[ "$rc" -ne 0 ] || no "a 328P's signature was not refused"
grep -q "signature 1E 95 0F (atmega328p), but the image is for the attiny85 (1E 93 0B)" "$tmp/err" ||
	{ no "the refusal does not name both parts:"; cat "$tmp/err"; }

exit "$fail"
