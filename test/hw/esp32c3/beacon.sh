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
# usage: test/hw/esp32c3/beacon.sh [--dry-run] [-p PORT] [-T SECONDS] [-l LOG]
#        (MOTE: the mote binary, default ./mote)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
proj=$here/beacon
dry=0
port=
secs=
log=
while [ $# -gt 0 ]; do
	case $1 in
	--dry-run) dry=1 ;;
	-p) port=$2; shift ;;
	-T) secs=$2; shift ;;
	-l) log=$2; shift ;;
	*) echo "usage: $0 [--dry-run] [-p PORT] [-T SECONDS] [-l LOG]" >&2; exit 2 ;;
	esac
	shift
done
[ -n "$secs" ] || { [ "$dry" -eq 1 ] && secs=60 || secs=600; }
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
echo "size  beacon: $blob"
echo "size  beacon: $mline"
if [ -z "$mote_code" ] || [ -z "$limit" ]; then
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
	echo "ok    beacon: mote flash --dry-run plans the bootloader, the partition table and beacon.bin"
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
		echo "FAIL  beacon: the simulator run"
		exit 1
	fi
	# the log names its image as given; the committed one names sim.mt
	if sh "$here/check_beacon.sh" -m "$secs" "$out"; then :; else fail=1; fi
	if [ -z "$log" ]; then
		grep -v '^#' "$out" >"$tmp/new"
		grep -v '^#' "$here/beacon.sim.log" | head -n "$(wc -l <"$tmp/new")" >"$tmp/old"
		if cmp -s "$tmp/new" "$tmp/old"; then
			echo "ok    beacon: the simulator's $(wc -l <"$tmp/new" | tr -d ' ') frames are the committed log's first ones"
		else
			diff "$tmp/old" "$tmp/new" | head -20
			echo "FAIL  beacon: the simulator's frames differ from test/hw/esp32c3/beacon.sim.log's"
			fail=1
		fi
	fi
	if sh "$here/check_beacon.sh" -m 600 "$here/beacon.sim.log"; then :; else fail=1; fi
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
[ -n "$log" ] || log=$here/beacon.board.log
if ! "$mote" flash --std "$root/std" ${port:+--port "$port"} "$proj" --monitor --frames --until "${secs}s" >"$tmp/board" 2>&1; then
	cat "$tmp/board"
	exit 1
fi
# the flash's lines, then the monitor's: the log starts at its header
sed -n '/^# monitor /,$p' "$tmp/board" >"$log"
echo "wrote $log"
sh "$here/check_beacon.sh" -m "$secs" "$log"
