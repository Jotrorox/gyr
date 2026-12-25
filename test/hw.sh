#!/bin/sh
# The hardware gate's checks that need no hardware (docs/hw.md §8):
#
#   1. ten simulated minutes of the heartbeat program behind the
#      micronucleus model, ten bouncing presses, the log decoded as `gyr
#      flash --monitor` prints it (gyr sim --log): it must equal the
#      committed test/hw/attiny85/heartbeat.sim.log (simulator output,
#      not a board log; UPDATE=1 rewrites it) and pass
#      test/hw/check_heartbeat.sh;
#      The same on the Uno's model (test/hw/atmega328p/heartbeat.sim.log),
#      checked with check_heartbeat.sh -P atmega328p;
#   2. check_heartbeat.sh refuses what it must: a press missing, the
#      period 3 % off, five minutes, a restart, bad usage; and takes a
#      period 1.5 % off;
#   3. test/hw/usb_period.sh on recorded runs (test/hw/fixtures, and the
#      board's test/hw/attiny85/probe.board.events once committed), its
#      -r record read back with -f, and a fake poll and clock (USB_POLL,
#      USB_CLOCK, USB_SLEEP);
#   4. Ten AHT20 readings behind the micronucleus model, the recorded
#      temperature log, and the checker's refusals.
#   5. The RP2350 AHT20 and BMP280 board capture, with negative checks
#      for an incorrect ID, a dropped sample and a failed DMA transfer.
#
#   sh test/hw.sh GYR ROOT
set -u
gyr=$1
root=$2
cd "$root" || exit 2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hw.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM
# the cache in $tmp, unless test/run.sh gave one: none in the tree's projects
if [ -z "${GYR_CACHE:-}" ]; then
	GYR_CACHE=$tmp/cache
	export GYR_CACHE
fi
fail=0

ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; [ -f "$tmp/out" ] && sed 's/^/      /' "$tmp/out"; fail=1; }
# expect STATUS NAME CMD...: CMD exits with STATUS.
expect() {
	want=$1 name=$2
	shift 2
	"$@" >"$tmp/out" 2>&1
	got=$?
	if [ "$got" -eq "$want" ]; then ok "$name"; else bad "$name (exit $got, not $want)"; fi
}
# has TEXT NAME: the last command's output holds TEXT.
has() {
	if grep -F -- "$1" "$tmp/out" >/dev/null; then ok "$2"; else bad "$2 (no '$1')"; fi
}

check=test/hw/check_heartbeat.sh
usb=test/hw/usb_period.sh
log=test/hw/attiny85/heartbeat.sim.log

# 1. Ten simulated minutes.
expect 0 "heartbeat: ten minutes in the simulator" "$gyr" sim test/hw/attiny85/heartbeat \
	--script test/hw/attiny85/heartbeat/ten_minutes.script --log "$tmp/heartbeat.sim.log"
has "boot      micronucleus at 2 (0.121 us), after power-on; the program from 97531504 (5.911 s)" \
	"heartbeat: behind the micronucleus model"
if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$tmp/heartbeat.sim.log" "$log"; then
	cp "$tmp/heartbeat.sim.log" "$log"
	echo "UPDATED $log"
fi
if cmp -s "$tmp/heartbeat.sim.log" "$log"; then
	ok "heartbeat: the log equals $log"
else
	diff "$log" "$tmp/heartbeat.sim.log" >"$tmp/out" 2>&1
	bad "heartbeat: the log differs from $log (UPDATE=1 rewrites it)"
fi
expect 0 "check_heartbeat: the simulator's log" sh "$check" "$log"
has "button    10 toggles, 10 expected" "check_heartbeat: ten presses, ten toggles"
has "period    0.500457 s measured" "check_heartbeat: the period"

# 1b. The same ten minutes on the Uno's model (test/hw/atmega328p).
log328=test/hw/atmega328p/heartbeat.sim.log
expect 0 "heartbeat (atmega328p): ten minutes in the simulator" "$gyr" sim \
	test/hw/atmega328p/heartbeat --script test/hw/atmega328p/heartbeat/ten_minutes.script \
	--log "$tmp/heartbeat328.sim.log"
if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$tmp/heartbeat328.sim.log" "$log328"; then
	cp "$tmp/heartbeat328.sim.log" "$log328"
	echo "UPDATED $log328"
fi
if cmp -s "$tmp/heartbeat328.sim.log" "$log328"; then
	ok "heartbeat (atmega328p): the log equals $log328"
else
	diff "$log328" "$tmp/heartbeat328.sim.log" >"$tmp/out" 2>&1
	bad "heartbeat (atmega328p): the log differs from $log328 (UPDATE=1 rewrites it)"
fi
expect 0 "check_heartbeat -P atmega328p: the simulator's log" sh "$check" -P atmega328p "$log328"
has "period    0.500736 s measured" "check_heartbeat -P atmega328p: the Uno's period"
has "button    10 toggles, 10 expected" "check_heartbeat -P atmega328p: ten presses"
expect 1 "check_heartbeat: the Uno's period is 0.056 % off the Digispark's" sh "$check" -t 0.01 "$log328"
has "+0.056 %" "check_heartbeat: says by how much"
expect 2 "check_heartbeat: no part 'uno'" sh "$check" -P uno "$log328"

# The Uno's programs go to its bootloader (docs/flash.md §3).
# (MSYS2_ARG_CONV_EXCL: Git for Windows' sh hands /dev/null over as nul)
expect 0 "flash (atmega328p): the arduino programmer, dry" env MSYS2_ARG_CONV_EXCL=/dev/ "$gyr" \
	flash test/hw/atmega328p/blink --dry-run --port /dev/null
has "arduino: would write the atmega328p (signature 1E 95 0F) on /dev/null at 115200 baud: 26 bytes in 1 page of 128" \
	"flash (atmega328p): STK500v1 to optiboot at 115200 baud"

# 2. What the checker must refuse.
awk '!/button PB0 toggle 4$/' "$log" >"$tmp/nine.log"
expect 1 "check_heartbeat: a press missing" sh "$check" "$tmp/nine.log"
has "9 button toggles, not 10" "check_heartbeat: says how many"
awk '/^#/ { print; next } { $1 = sprintf("%.6f", $1 * 1.03); print }' "$log" >"$tmp/slow.log"
expect 1 "check_heartbeat: 3 % slow" sh "$check" "$tmp/slow.log"
has "more than 2 %" "check_heartbeat: says how far"
awk '/^#/ { print; next } { $1 = sprintf("%.6f", $1 * 0.985); print }' "$log" >"$tmp/fast.log"
expect 0 "check_heartbeat: 1.5 % fast is within 2 %" sh "$check" -m 590 "$tmp/fast.log"
awk '/^#/ || $1 < 305' "$log" >"$tmp/short.log"
expect 1 "check_heartbeat: five minutes" sh "$check" "$tmp/short.log"
has "less than 600 s" "check_heartbeat: says the length"
{ cat "$log"; echo "606.000000 info  led PB1 toggle 1"; } >"$tmp/restart.log"
expect 1 "check_heartbeat: a restart" sh "$check" "$tmp/restart.log"
has "the program restarted" "check_heartbeat: says it restarted"
awk '!/led PB1 toggle 7$/' "$log" >"$tmp/lost.log"
expect 0 "check_heartbeat: a lost heartbeat record" sh "$check" "$tmp/lost.log"
has "lost      1 heartbeat record" "check_heartbeat: says it lost one"
expect 2 "check_heartbeat: no log" sh "$check"
expect 2 "check_heartbeat: an unreadable log" sh "$check" "$tmp/none.log"

# 3. usb_period.sh.
expect 0 "usb_period: three runs of 61.3 s" sh "$usb" -f test/hw/fixtures/usb_ok.events
has "absence 3 lasted 61.250 s, within the window" "usb_period: times each absence"
expect 1 "usb_period: a run of 128 s" sh "$usb" -f test/hw/fixtures/usb_long.events
has "OUTSIDE the window" "usb_period: says which"
expect 1 "usb_period: 30 s runs are not 60 s" sh "$usb" -T 30 -f test/hw/fixtures/usb_ok.events
expect 0 "usb_period: two runs suffice with -c 2" sh "$usb" -c 2 -f test/hw/fixtures/usb_ok.events
expect 0 "usb_period: -r records what -f reads" sh "$usb" -f test/hw/fixtures/usb_ok.events -r "$tmp/rec.events"
expect 0 "usb_period: the recorded run, read back" sh "$usb" -f "$tmp/rec.events"
has "absence 3 lasted 61.250 s, within the window" "usb_period: the same absences"
expect 2 "usb_period: an unwritable record" sh "$usb" -f test/hw/fixtures/usb_ok.events -r "$tmp/no/such.events"
# The board's run of the probe, when one is committed (test/hw/README.md):
# what the board did, checked again with today's script.
board=test/hw/attiny85/probe.board.events
if [ -f "$board" ]; then
	expect 0 "usb_period: the board's run ($board)" sh "$usb" -f "$board"
fi
expect 2 "usb_period: bad usage" sh "$usb" -x
expect 2 "usb_period: an unreadable file" sh "$usb" -f "$tmp/none.events"
# The live loop on a fake device: each poll is 100 ms of fake time; the
# bootloader is there for 1 s of every 8.3, a probe of 6 s and 1.3 s back.
echo 0 >"$tmp/count"
cat >"$tmp/poll.sh" <<POLL
n=\$(( \$(cat "$tmp/count") + 1 ))
echo "\$n" >"$tmp/count"
awk -v n="\$n" 'BEGIN { t = n * 0.1; t -= int(t / 8.3) * 8.3; print (t < 1 ? "present" : "absent") }'
POLL
expect 0 "usb_period: the live loop on a fake poll and clock" env USB_POLL="sh $tmp/poll.sh" \
	USB_CLOCK="awk '{ printf \"%.3f\\n\", \$1 * 0.1 }' $tmp/count" USB_SLEEP=true \
	sh "$usb" -T 6 -c 2 -i 0.1
has "clock resolution 0.001 s" "usb_period: the clock's resolution"
has "absence 2 lasted 7.300 s, within the window" "usb_period: the live loop times them"
expect 1 "usb_period: the time runs out" env USB_POLL="echo present" \
	USB_CLOCK="sh -c 'n=\$(( \$(cat $tmp/count) + 1 )); echo \$n >$tmp/count; echo \$n'" \
	USB_SLEEP=true sh "$usb" -w 20
has "before the time ran out" "usb_period: says the time ran out"

# 4. Ten AHT20 readings and the checks on the decoded temperatures.
tcheck=test/hw/check_temp.sh
tlog=test/hw/attiny85/log_temp_aht20.sim.log
expect 0 "log_temp: ten readings in the simulator" "$gyr" sim \
	std/drivers/aht20/examples/log_temp.gyr --script test/hw/attiny85/log_temp_aht20/ten_readings.script \
	--log "$tmp/log_temp.sim.log"
has "aht20     0x38: 10 measurements, 10 read out" "log_temp: ten measurements read out"
if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$tmp/log_temp.sim.log" "$tlog"; then
	cp "$tmp/log_temp.sim.log" "$tlog"
	echo "UPDATED $tlog"
fi
if cmp -s "$tmp/log_temp.sim.log" "$tlog"; then
	ok "log_temp: the log equals $tlog"
else
	diff "$tlog" "$tmp/log_temp.sim.log" >"$tmp/out" 2>&1
	bad "log_temp: the log differs from $tlog (UPDATE=1 rewrites it)"
fi
expect 0 "check_temp: the simulator's log" sh "$tcheck" "$tlog"
has "range     21.500 .. 23.000 C" "check_temp: the temperatures"
has "period    2.082932 s measured" "check_temp: the period"
awk '!/reading 7:/' "$tlog" >"$tmp/t_lost.log"
expect 0 "check_temp: a lost record" sh "$tcheck" -n 9 "$tmp/t_lost.log"
has "lost      1 record" "check_temp: says it lost one"
expect 1 "check_temp: nine readings are not ten" sh "$tcheck" "$tmp/t_lost.log"
sed 's/reading 4: 22.250 C/reading 4: the AHT20 does not answer/' "$tlog" >"$tmp/t_err.log"
expect 1 "check_temp: a failed reading" sh "$tcheck" -n 9 "$tmp/t_err.log"
has "1 reading failed (the first: reading 4: the AHT20 does not answer)" "check_temp: says which"
sed 's/reading 5: 22.250 C/reading 5: 85.000 C/' "$tlog" >"$tmp/t_hot.log"
expect 1 "check_temp: 85 C is no room" sh "$tcheck" "$tmp/t_hot.log"
has "reading 5 is 85.000 C" "check_temp: says which reading"
awk '/^#/ { print; next } { $1 = sprintf("%.6f", $1 * 1.03); print }' "$tlog" >"$tmp/t_slow.log"
expect 1 "check_temp: 3 % slow" sh "$tcheck" "$tmp/t_slow.log"
has "more than 2 %" "check_temp: says how far"
{ cat "$tlog"; echo "26.000000 info  reading 1: 23.000 C"; } >"$tmp/t_restart.log"
expect 1 "check_temp: a restart" sh "$tcheck" "$tmp/t_restart.log"
has "the program restarted" "check_temp: says it restarted"
{ echo "0.000001 ?     skipped 3 bytes that start no record"; cat "$tlog"; } >"$tmp/t_noise.log"
expect 0 "check_temp: noise before the first record" sh "$tcheck" "$tmp/t_noise.log"
has "skipped   1 stretch" "check_temp: says it skipped it"
expect 2 "check_temp: no log" sh "$tcheck"
expect 2 "check_temp: an unreadable log" sh "$tcheck" "$tmp/none.log"
expect 2 "check_temp: a bad option" sh "$tcheck" -x "$tlog"

# 5. The RP2350 capture exercises interrupt-driven I2C and DMA.
clog=test/hw/rp2350/aht20.board.log
ccheck=test/hw/check_climate.sh
expect 0 "climate: AHT20 and BMP280 board capture" sh "$ccheck" "$clog"
has "26 pairs" "climate: all samples decoded"
sed 's/ID 0x58/ID 0x60/' "$clog" >"$tmp/id"
expect 1 "climate: wrong chip" sh "$ccheck" "$tmp/id"
sed '/AHT20 #3 /d' "$clog" >"$tmp/missing"
expect 1 "climate: missing reading" sh "$ccheck" "$tmp/missing"
sed 's/DMA TX.RX CRC OK/DMA check failed/' "$clog" >"$tmp/dma"
expect 1 "climate: failed DMA check" sh "$ccheck" "$tmp/dma"

[ "$fail" -eq 0 ]
