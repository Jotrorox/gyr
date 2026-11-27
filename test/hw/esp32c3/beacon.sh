#!/bin/sh
# The BLE beacon gate on an ESP32-C3 SuperMini (Phase 3 task 61,
# docs/beacon.md): test/hw/esp32c3/beacon, doc.pdf's beacon with an SHT40
# on GPIO6 (SDA) and GPIO7 (SCL). The board run builds it, checks its size
# (Mote's bytes beside the blob against bench/gates.txt's c3_beacon line),
# flashes it with its bootloader and partition table through the ROM
# loader, and keeps the monitor on the USB-Serial-JTAG port for -T SECONDS
# (default 600) with --frames, into test/hw/esp32c3/beacon.board.log
# (-l LOG), which check_beacon.sh then checks: sequence numbers in order,
# plausible temperatures, the 5 s period, ten minutes. A phone's scanner
# shows mote-temp meanwhile (test/hw/esp32c3/ble.sh asks about that).
#
# --dry-run (in the suite): no board. The size and the flash plan as
# above; then the simulator's program (beacon/sim.mt: the same sample
# task, a stub in place of Espressif's controller, docs/beacon.md §4)
# for -T SECONDS (default 60) against a mock SHT40 whose temperature steps
# every minute, its frames decoded as the monitor decodes them, checked by
# check_beacon.sh and compared with the first frames of the committed
# ten-minute simulator log test/hw/esp32c3/beacon.sim.log, which is
# checked too. With -l LOG the simulator's log is written to LOG (`-T 600
# -l test/hw/esp32c3/beacon.sim.log` makes the committed one). Nothing is
# flashed and no board log is written.
#
# --sleep: the deep-sleep variant, test/hw/esp32c3/beacon_sleep (docs/beacon.md
# §7): a frame per wake, 3 s of advertising, 30 s of deep sleep, the
# sequence number in rtc_sram; its logs are beacon_sleep.board.log and
# beacon_sleep.sim.log, checked with check_beacon.sh -s -p 33. On a board,
# -c CURRENT (as "12.5 uA") is the sleep current a person measured once by
# hand in series with the board's supply, written as the log's
# "# sleep current:" line; without it the line says "not measured", which
# check_beacon.sh -s refuses on a board log. The simulator's log says it was
# not measured. --dry-run runs -T SECONDS (default 140: five wakes) on the
# simulator's deep-sleep model (docs/sim_esp.md §15).
#
# -S aht20: a board whose sensor is an AHT20 (the AHT20 + BMP280 breakout,
# docs/drivers.md §8) on the same pins. The board run then flashes a copy
# of the project made in its temporary directory, as http.sh makes its:
# the driver aht20 in place of sht40 (the same Dev, read_celsius and Error),
# mote.toml's paths made relative to there, the lock dropped (it records
# the tree's paths; the blobs are checked against their hashes beside them
# all the same). The size line and the dry run stay the committed program's.
#
# usage: test/hw/esp32c3/beacon.sh [--sleep [-c CURRENT]] [--dry-run] [-S sht40|aht20] [-p PORT] [-T SECONDS] [-l LOG]
#        (MOTE: the mote binary, default ./mote)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
dry=0
sleep=0
current=
port=
secs=
log=
sensor=sht40
while [ $# -gt 0 ]; do
	case $1 in
	--dry-run) dry=1 ;;
	--sleep) sleep=1 ;;
	-c) current=$2; shift ;;
	-S) sensor=$2; shift ;;
	-p) port=$2; shift ;;
	-T) secs=$2; shift ;;
	-l) log=$2; shift ;;
	*) echo "usage: $0 [--sleep [-c CURRENT]] [--dry-run] [-S sht40|aht20] [-p PORT] [-T SECONDS] [-l LOG]" >&2; exit 2 ;;
	esac
	shift
done
case $sensor in
sht40 | aht20) ;;
*) echo "beacon.sh: -S takes sht40 or aht20" >&2; exit 2 ;;
esac
if [ "$sleep" -eq 1 ]; then
	name=beacon_sleep
	check="-s -p 33"
	short=140
else
	name=beacon
	check=
	short=60
fi
proj=$here/$name
[ -n "$secs" ] || { [ "$dry" -eq 1 ] && secs=$short || secs=600; }
case $log in
'' | /*) ;;
*) log=$(pwd)/$log ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-beacon.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0

# 1. the size: Mote's bytes beside the C objects (docs/link.md §8.1)
if ! (cd "$proj/src" && "$mote" size --std "$root/std" main.mt) >"$tmp/size" 2>"$tmp/err"; then
	cat "$tmp/err"
	echo "FAIL  beacon: mote size fails" >&2
	exit 1
fi
blob=$(grep '^linked C objects:' "$tmp/size")
mline=$(grep '^mote code ' "$tmp/size")
mote_code=$(echo "$mline" | awk '{ print $3 }')
limit=$(awk '$1 == "c3_beacon" { print $2 }' "$root/bench/gates.txt")
echo "size  $name: $blob"
echo "size  $name: $mline"
if [ "$sleep" -eq 1 ]; then
	:   # the gate's line is the always-on beacon's
elif [ -z "$mote_code" ] || [ -z "$limit" ]; then
	echo "FAIL  beacon: no mote code line, or no c3_beacon line in bench/gates.txt" >&2
	fail=1
elif [ "$mote_code" -gt "$limit" ]; then
	echo "FAIL  beacon: $mote_code bytes of Mote code, more than bench/gates.txt's $limit"
	fail=1
else
	echo "ok    beacon: $mote_code bytes of Mote code beside the blob, within bench/gates.txt's $limit (doc.pdf's line: 6144)"
fi

# 2. the flash plan: bootloader, partition table, application
if "$mote" flash --dry-run --std "$root/std" "$proj" >"$tmp/plan" 2>&1 && grep -q '^esp: plan' "$tmp/plan"; then
	echo "ok    $name: mote flash --dry-run plans the bootloader, the partition table and $name.bin"
else
	cat "$tmp/plan"
	echo "FAIL  beacon: mote flash --dry-run"
	fail=1
fi

if [ "$dry" -eq 1 ]; then
	# 3. the simulator: the mock SHT40 from 21.50 C, a quarter of a degree
	# warmer every minute
	{
		echo "until ${secs}s"
		echo "i2c GPIO6 GPIO7"
		echo "sht40 0x44 21.5 45"
		m=1
		while [ $((m * 60)) -lt "$secs" ]; do
			awk -v m="$m" 'BEGIN { printf "at %ds: sht40 0x44 %.2f %d\n", m * 60, 21.5 + m * 0.25, 45 - m }'
			m=$((m + 1))
		done
	} >"$tmp/beacon.sim"
	out=${log:-$tmp/beacon.log}
	if ! (cd "$proj" && "$mote" sim --std "$root/std" --frames --log "$out" sim.mt "$tmp/beacon.sim") \
		>"$tmp/run" 2>&1; then
		cat "$tmp/run"
		echo "FAIL  $name: the simulator run"
		exit 1
	fi
	if [ "$sleep" -eq 1 ]; then
		# the header's current: none is measured in a simulator
		sed '1a\
# sleep current: not measured (simulator output: a board'"'"'s is measured by hand, beacon.sh -c)' "$out" >"$tmp/hdr"
		cat "$tmp/hdr" >"$out"
		grep '^RTC_CNTL ' "$tmp/run" | sed "s/^RTC_CNTL */sim   $name: RTC_CNTL: /"
	fi
	# the log names its image as given; the committed one names sim.mt
	# shellcheck disable=SC2086
	if sh "$here/check_beacon.sh" $check -m "$secs" "$out"; then :; else fail=1; fi
	if [ -z "$log" ]; then
		grep -v '^#' "$out" >"$tmp/new"
		grep -v '^#' "$here/$name.sim.log" | head -n "$(wc -l <"$tmp/new")" >"$tmp/old"
		if cmp -s "$tmp/new" "$tmp/old"; then
			echo "ok    $name: the simulator's $(wc -l <"$tmp/new" | tr -d ' ') frames are the committed log's first ones"
		else
			diff "$tmp/old" "$tmp/new" | head -20
			echo "FAIL  $name: the simulator's frames differ from test/hw/esp32c3/$name.sim.log's"
			fail=1
		fi
	fi
	# shellcheck disable=SC2086
	if sh "$here/check_beacon.sh" $check -m 600 "$here/$name.sim.log"; then :; else fail=1; fi
	if [ "$sleep" -eq 1 ]; then
		sed '4d' "$here/$name.sim.log" >"$tmp/lost.log"
		# shellcheck disable=SC2086
		if sh "$here/check_beacon.sh" $check "$tmp/lost.log" >/dev/null; then
			echo "FAIL  check_beacon: a wake whose frame is lost passes"
			fail=1
		else
			echo "ok    check_beacon: a wake whose frame is lost is refused"
		fi
		echo "plan  $name: mote flash ${port:+--port $port }test/hw/esp32c3/$name --monitor --frames --until 600s; the sleep current measured by hand (-c); check_beacon.sh -s -p 33"
		exit $fail
	fi
	# 4. what check_beacon.sh must refuse, made from the committed log
	sim=$here/beacon.sim.log
	refuse() {   # WHAT EXPECTED-EXIT [check_beacon.sh options] < LOG
		what=$1
		want=$2
		shift 2
		cat >"$tmp/bad.log"
		sh "$here/check_beacon.sh" "$@" "$tmp/bad.log" >"$tmp/bad.out" 2>&1
		got=$?
		if [ "$got" -eq "$want" ]; then
			echo "ok    check_beacon: $what (exit $got)"
		else
			cat "$tmp/bad.out"
			echo "FAIL  check_beacon: $what: exit $got, not $want"
			fail=1
		fi
	}
	sed '30d' "$sim" | refuse "a lost frame is refused" 1
	sed '30p' "$sim" | refuse "a repeated frame is refused" 1
	sed '40s/: \(..\) \(..\) .. .. 07/: \1 \2 00 40 07/' "$sim" |
		refuse "64 C is refused as implausible" 1
	sed '50a\
50.000000 ?     frame dropped (16 bytes): its CRC-8 does not check' "$sim" | refuse "a dropped frame is refused" 1
	head -n 61 "$sim" | refuse "five minutes are refused for ten" 1
	refuse "a sleep log without its current is refused" 1 -s <"$sim"
	sed '1a\
# sleep current: not measured (simulator output)' "$sim" | refuse "a simulator log says the current is not measured" 0 -s
	sed '1s/.*/# monitor \/dev\/ttyACM0 at 115200 baud, frames of main.fmt; times are the host'"'"'s, from opening the port/; 1a\
# sleep current: not measured' "$sim" | refuse "a board log must give the current as a number" 1 -s
	sed '1s/.*/# monitor \/dev\/ttyACM0 at 115200 baud, frames of main.fmt; times are the host'"'"'s, from opening the port/; 1a\
# sleep current: 12.5 uA' "$sim" | refuse "a board log with its current as a number" 0 -s
	sed '1s/.*/# a log of something else/' "$sim" | refuse "a log without the monitor's or the simulator's header is refused" 1
	echo "plan  beacon: mote flash ${port:+--port $port }test/hw/esp32c3/beacon --monitor --frames --until 600s > beacon.board.log; check_beacon.sh beacon.board.log"
	exit $fail
fi

[ "$fail" -eq 0 ] || exit 1
[ -n "$log" ] || log=$here/$name.board.log
flashed=$proj
if [ "$sensor" = aht20 ]; then
	flashed=$tmp/$name
	cp -R "$proj" "$flashed" || exit 2
	rm -f "$flashed/mote.lock"
	find "$flashed" -name '*.mt' -exec sed -i.orig 's/sht40/aht20/g; s/the SHT40/the AHT20/g' {} + || exit 2
	find "$flashed" -name '*.orig' -exec rm -f {} +
	up=$(cd "$flashed" && pwd -P | sed 's#[^/][^/]*#..#g; s#^/##')
	sed "s#\"\.\./\.\./\.\./\.\./#\"$up$root/#g" "$proj/mote.toml" >"$flashed/mote.toml" || exit 2
	echo "board $name: an AHT20 in place of the SHT40, from a copy in $flashed"
fi
# the monitor kept 10 s past the span checked: it opens as the board
# resets, and the first frame comes a period later, after the controller
# is up (a SuperMini, 2026-11-27: 4.7 s)
if ! (cd "$tmp" && exec "$mote" flash --std "$root/std" ${port:+--port "$port"} "$flashed" --monitor --frames --until "$((secs + 10))s") >"$tmp/board" 2>&1; then
	cat "$tmp/board"
	exit 1
fi
# the flash's lines, then the monitor's: the log starts at its header;
# the deep-sleep log carries the current a person measured, or says not
sed -n '/^# monitor /,$p' "$tmp/board" >"$log"
if [ "$sleep" -eq 1 ]; then
	sed "1a\\
# sleep current: ${current:-not measured}" "$log" >"$tmp/hdr"
	cat "$tmp/hdr" >"$log"
fi
echo "wrote $log"
# shellcheck disable=SC2086
sh "$here/check_beacon.sh" $check -m "$secs" "$log"
