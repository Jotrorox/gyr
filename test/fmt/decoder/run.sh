#!/bin/sh
# The decoder swap (docs/fmt.md §10.4, Phase 4 task 78's Done line):
# gyr --monitor's output byte-identical before and after std.fmt.decode
# replaced src/fmt.c's decoder.
#
#   sh test/fmt/decoder/run.sh GYR ROOT [GYR_C]
#
# GYR is the final gyr; GYR_C the stage 0 meson.build keeps beside it
# (default: GYR's directory's gyr-c), whose decoder is
# the C one. Checked:
#   1. what each says it links (gyr --version): the Gyr decoder on a
#      machine the bootstrap runs on (macOS or Linux on AArch64), unless
#      the build was told -Ddecoder=c; elsewhere there is nothing to
#      compare and the rest is skipped with the reason;
#   2. the committed captures through gyr flash --dry-run --monitor:
#      test/fmt's hello, dropped and frames captures;
#   3. the Phase 1-3 logs: each program of a committed simulator log run
#      for a short while (FULL=1: as long as the committed log, FULL=2 the
#      ws2812 log's hours too) by the
#      stage 0 gyr with --log and --capture, the capture decoded by both
#      through --monitor, both --logs and both monitors compared byte for
#      byte, and the records against the committed log's first ones (FULL=1:
#      the whole log): the ws2812 frame log of the Phase 2 gate on the
#      RP2350, the C3 beacon's and the deep-sleep beacon's frames, the
#      heartbeats of the ATtiny85 and the ATmega328P, the two log_temps;
#   4. test/fmt/decoder/gen.c's table and captures, for three seeds:
#      20 000 records, noise, resynchronisation and cut-short records, and
#      3 000 frames good and bad, through --monitor.

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$PWD/$root ;; esac
mc=${3:-$(dirname "$gyr")/gyr-c}
case $mc in /* | [A-Za-z]:/*) ;; *) mc=$PWD/$mc ;; esac
CC=${CC:-cc}

fail=0
pass=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1"; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-decoder.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# 1. which decoder each links
v=$("$gyr" --version | sed -n 's/^log decoder: //p')
case $(uname -s)-$(uname -m) in
Darwin-arm64 | Linux-aarch64 | Linux-arm64) native=1 ;;
*) native=0 ;;
esac
case $v in
std.fmt.decode*) ok "gyr links the decoder written in Gyr: $v" ;;
"src/fmt.c (C)")
	if [ "$native" = 1 ] && [ "${GYR_C_DECODER:-0}" != 1 ] && [ "${COVERAGE:-0}" != 1 ]; then
		bad "gyr links the C decoder on $(uname -s)-$(uname -m), where meson.build's bootstrap builds std/fmt/decode"
	else
		echo "skip  gyr keeps the C decoder here ($(uname -s)-$(uname -m)${GYR_C_DECODER:+, GYR_C_DECODER=1}): no Gyr decoder to compare (docs/fmt.md §10.3)"
	fi
	echo "decoder.sh: $pass passed, $fail failed"
	[ "$fail" -eq 0 ]
	exit
	;;
*) bad "gyr --version names no log decoder: '$v'" ;;
esac
if [ ! -x "$mc" ]; then
	bad "no stage 0 gyr at $mc (meson.build keeps it beside gyr where there are two stages)"
	echo "decoder.sh: $pass passed, $fail failed"
	exit 1
fi
vc=$("$mc" --version | sed -n 's/^log decoder: //p')
if [ "$vc" = "src/fmt.c (C)" ]; then
	ok "the stage 0 gyr links the C decoder"
else
	bad "the stage 0 gyr names '$vc' as its decoder, not src/fmt.c"
fi

# both monitors on one capture, compared; $1 the name, then the arguments
monitors() {
	name=$1
	shift
	(cd "$tmp" && "$mc" flash --dry-run --monitor "$@") >"$tmp/c.out" 2>&1
	rc=$?
	(cd "$tmp" && "$gyr" flash --dry-run --monitor "$@") >"$tmp/m.out" 2>&1
	rm=$?
	if [ "$rc" -ne 0 ]; then
		tail -n 5 "$tmp/c.out"
		bad "$name: the stage 0 gyr's --monitor (exit $rc)"
	elif [ "$rm" -eq 0 ] && cmp -s "$tmp/c.out" "$tmp/m.out"; then
		ok "$name: --monitor byte-identical ($(grep -c . "$tmp/m.out") lines, $(wc -c <"$tmp/m.out" | tr -d ' ') bytes)"
	else
		diff "$tmp/c.out" "$tmp/m.out" | head -n 20
		bad "$name: --monitor differs between the C and the Gyr decoder (exit $rc and $rm)"
	fi
}

# 2. the committed captures
cp "$root/test/fmt/hello.sim-capture" "$root/test/fmt/dropped.sim-capture" \
	"$root/test/fmt/frames.capture" "$tmp/"
"$gyr" check --logs --target attiny85 --std "$root/std" "$root/test/fmt/hello.gyr" >"$tmp/hello.fmt" 2>/dev/null
monitors "test/fmt/hello.sim-capture" hello.fmt --port hello.sim-capture --baud 9600
monitors "test/fmt/dropped.sim-capture" hello.fmt --port dropped.sim-capture --baud 9600
monitors "test/fmt/frames.capture" hello.fmt --frames --port frames.capture --baud 9600

# 3. the logs: NAME LOG FRAMES BAUD SHORT FULL DIR PROG TARGET (- for the
# project's), then the rest of gyr sim's arguments
logcase() {
	name=$1 log=$2 frames=$3 baud=$4 short=$5 full=$6 dir=$7 prog=$8 target=$9
	shift 9
	tg=
	[ "$target" = - ] || tg="--target $target"
	secs=$short
	# FULL=1: each log's whole length, but the ws2812 frame log's ten
	# minutes of two cores take hours (FULL=2 runs them too)
	if [ "${FULL:-0}" = 2 ] || { [ "${FULL:-0}" = 1 ] && [ "$name" != ws2812 ]; }; then
		secs=$full
	fi
	fl=
	[ "$frames" = 1 ] && fl=--frames
	# shellcheck disable=SC2086
	if ! (cd "$dir" && "$mc" sim $fl $tg --std "$root/std" --until "${secs}s" --log "$tmp/c.log" \
		--capture "$tmp/$name.capture" "$prog" "$@") >"$tmp/run" 2>&1; then
		tail -n 5 "$tmp/run"
		bad "$name: the stage 0 gyr's run"
		return
	fi
	# shellcheck disable=SC2086
	(cd "$dir" && "$gyr" sim $fl $tg --std "$root/std" --until "${secs}s" --log "$tmp/m.log" \
		"$prog" "$@") >/dev/null 2>&1
	if cmp -s "$tmp/c.log" "$tmp/m.log"; then
		ok "$name: gyr sim --log byte-identical, ${secs} s ($(grep -vc '^#' "$tmp/m.log") lines)"
	else
		diff "$tmp/c.log" "$tmp/m.log" | head -n 20
		bad "$name: gyr sim --log differs between the C and the Gyr decoder"
	fi
	k=$(grep -vc '^#' "$tmp/m.log")
	grep -v '^#' "$root/$log" | head -n "$k" >"$tmp/old"
	grep -v '^#' "$tmp/m.log" >"$tmp/new"
	if [ "$k" -gt 0 ] && cmp -s "$tmp/old" "$tmp/new"; then
		ok "$name: its $k records are $log's first $k"
	else
		diff "$tmp/old" "$tmp/new" | head -n 10
		bad "$name: the records against $log"
	fi
	# the table, and both monitors on the capture
	# shellcheck disable=SC2086
	if ! (cd "$dir" && "$gyr" check --logs $tg --std "$root/std" "$prog") >"$tmp/$name.fmt" \
		2>"$tmp/err"; then
		cat "$tmp/err"
		bad "$name: gyr check --logs"
		return
	fi
	# shellcheck disable=SC2086
	monitors "$name" "$name.fmt" $fl --port "$name.capture" --baud "$baud"
}

hw=$root/test/hw
logcase ws2812 test/hw/rp2350/ws2812.sim.log 0 115200 0.4 601 "$root/std/drivers/ws2812/examples" \
	two_cores.gyr rp2350
# the beacons' script: beacon.sh's, the SHT40 a quarter of a degree warmer each minute
{
	echo "i2c GPIO6 GPIO7"
	echo "sht40 0x44 21.5 45"
	m=1
	while [ "$m" -lt 10 ]; do
		awk -v m="$m" 'BEGIN { printf "at %ds: sht40 0x44 %.2f %d\n", m * 60, 21.5 + m * 0.25, 45 - m }'
		m=$((m + 1))
	done
} >"$tmp/beacon.sim"
logcase beacon test/hw/esp32c3/beacon.sim.log 1 115200 30 600 "$hw/esp32c3/beacon" sim.gyr - \
	"$tmp/beacon.sim"
logcase beacon_sleep test/hw/esp32c3/beacon_sleep.sim.log 1 115200 120 600 "$hw/esp32c3/beacon_sleep" \
	sim.gyr - "$tmp/beacon.sim"
logcase heartbeat test/hw/attiny85/heartbeat.sim.log 0 115200 20 606.4 "$root" \
	test/hw/attiny85/heartbeat - --script test/hw/attiny85/heartbeat/ten_minutes.script
logcase heartbeat328 test/hw/atmega328p/heartbeat.sim.log 0 38400 20 600.5 "$root" \
	test/hw/atmega328p/heartbeat - --script test/hw/atmega328p/heartbeat/ten_minutes.script
logcase log_temp test/hw/attiny85/log_temp.sim.log 0 115200 25 25 "$root" \
	std/drivers/sht40/examples/log_temp.gyr - --script test/hw/attiny85/log_temp/ten_readings.script
logcase log_temp_aht20 test/hw/attiny85/log_temp_aht20.sim.log 0 115200 26 26 "$root" \
	std/drivers/aht20/examples/log_temp.gyr - \
	--script test/hw/attiny85/log_temp_aht20/ten_readings.script

# 4. the generated table and captures
if $CC -std=c11 -O1 -o "$tmp/gen" "$root/test/fmt/decoder/gen.c" 2>"$tmp/cc"; then
	for seed in 1 2 3; do
		mkdir -p "$tmp/g$seed"
		"$tmp/gen" "$seed" "$tmp/g$seed"
		monitors "gen.c seed $seed, records" "g$seed/gen.fmt" --port "g$seed/records.capture"
		monitors "gen.c seed $seed, frames" "g$seed/gen.fmt" --frames --port "g$seed/frames.capture"
	done
else
	cat "$tmp/cc"
	bad "test/fmt/decoder/gen.c does not compile with $CC"
fi

echo "decoder.sh: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
