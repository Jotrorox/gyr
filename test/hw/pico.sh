#!/bin/sh
# The Phase 2 hardware gate on one board, every step in order (task 29;
# test/hw/README.md, docs/hw.md §13): for the Pico (rp2040) or the Pico 2
# (rp2350, or rp2350-riscv: its Hazard3 cores, docs/hw.md §17),
#
#   1. the sizes: gyr size of test/hw/PART/blink and test/hw/echo for
#      the part, against the gate's lines on the RP2350 (bench/gates.txt;
#      the rv_ lines for rp2350-riscv, the Pico 2's Hazard3 cores);
#   2. blink by copy: test/hw/PART/blink.sh flashes it and asks what the
#      LED does; a yes goes to test/hw/PART/blink.board.log;
#   3. the echo: test/hw/echo.sh flashes test/hw/echo, sends the known
#      byte sequence over the serial port, writes
#      test/hw/PART/echo.board.log and checks it with check_echo.sh;
#   4. the Phase 2 gate (task 42, docs/hw.md §14): test/hw/ws2812.sh
#      flashes the ws2812 driver's two-core example, says what the strip
#      shows, records its frame log for ten minutes from the serial port
#      given with -w (GPIO4, UART1) into test/hw/PART/ws2812.log and checks
#      it with check_ws2812.sh; skipped on a board run without -w;
#   5. what to commit.
#
# Each flash needs the board in BOOTSEL mode (held while plugging it in);
# the script says when and waits for Enter.
#
# --dry-run does every step without a board, as the suite does
# (test/hw_pico.sh): a fake BOOTSEL drive (a directory with the boot
# ROM's INFO_UF2.TXT, taken away once a UF2 file lands on it, as the boot
# ROM does), echo_host fake on a pseudo-terminal for the board's UART, the
# logs in a temporary directory (never test/hw/PART/*.board.log), every
# question answered yes.
#
# usage: test/hw/pico.sh [--dry-run] [-p PORT] [-w PORT] rp2040|rp2350|rp2350-riscv
#        (GYR: the gyr binary, default build/gyr; GYR_PORT: the port,
#        default /dev/ttyACM0; CC: the C compiler)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
gyr=${GYR:-$root/build/gyr}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
export GYR="$gyr"
dry=0
port=${GYR_PORT:-/dev/ttyACM0}
usage="usage: test/hw/pico.sh [--dry-run] [-p PORT] [-w PORT] rp2040|rp2350|rp2350-riscv"
part=
wsport=
while [ $# -gt 0 ]; do
	case $1 in
	--dry-run) dry=1 ;;
	-p) [ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }; port=$2; shift ;;
	-w) [ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }; wsport=$2; shift ;;
	rp2040 | rp2350 | rp2350-riscv) part=$1 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
	shift
done
[ -n "$part" ] || { echo "$usage" >&2; exit 2; }
case $part in
rp2040) board="the Pico" id=RPI-RP2 ;;
rp2350) board="the Pico 2" id=RP2350 ;;
rp2350-riscv) board="the Pico 2 in RISC-V mode" id=RP2350 ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/hw-pico.XXXXXX") || exit 2
fake=
trap '[ -n "$fake" ] && kill "$fake" 2>/dev/null; rm -rf "$tmp"' EXIT
logs=$here/$part
yes=
boot=
if [ "$dry" -eq 1 ]; then
	logs=$tmp/logs
	mkdir -p "$logs"
	yes=-y
	export GYR_DRIVE="$tmp/drive" GYR_UF2_TIMEOUT_MS=10000
	${CC:-cc} -std=c11 -O2 -o "$tmp/echo_host" "$here/echo_host.c" || exit 2
	# idle for up to 10 minutes: the builds before the echo step may take
	# long (a sanitizer build of gyr); the trap stops it at the end
	"$tmp/echo_host" fake -i 600 >"$tmp/pty" &
	fake=$!
	n=0
	while [ ! -s "$tmp/pty" ] && [ "$n" -lt 100 ]; do sleep 0.05; n=$((n + 1)); done
	port=$(cat "$tmp/pty")
	echo "pico.sh: a dry run: the drive is $GYR_DRIVE, the board's UART is echo_host fake on $port"
fi

# bootsel: the board must show its drive now. A dry run makes the fake one
# and the boot ROM that takes the file and goes.
bootsel() {
	if [ "$dry" -eq 1 ]; then
		mkdir -p "$GYR_DRIVE"
		printf 'UF2 Bootloader v3.0\nModel: Raspberry Pi RP2\nBoard-ID: %s\n' "$id" >"$GYR_DRIVE/INFO_UF2.TXT"
		(
			n=0 last=
			while [ "$n" -lt 400 ]; do
				f=$(ls "$GYR_DRIVE"/*.uf2 2>/dev/null | head -n 1)
				if [ -n "$f" ]; then
					s=$(wc -c <"$f" | tr -d ' ')
					if [ "$s" = "$last" ] && [ $((s % 512)) -eq 0 ] && [ "$s" -gt 0 ]; then
						rm -rf "$GYR_DRIVE"
						exit 0
					fi
					last=$s
				fi
				sleep 0.05
				n=$((n + 1))
			done
		) &
		boot=$!
		return
	fi
	printf '\nHold BOOTSEL on %s while plugging it in, so that its %s drive mounts; then press Enter. ' "$board" "$id"
	read -r _
}
step() { printf '\n== %s\n' "$*"; }

step "1. sizes ($board, $part)"
lim() { awk -v n="$1" '$1 == n { print $2 }' "$root/bench/gates.txt"; }
fail=0
for p in "blink test/hw/$part/blink" "echo test/hw/echo"; do
	set -- $p
	n=$(cd "$tmp" && "$gyr" size "$root/$2" --target "$part" 2>&1 | awk 'NR == 1 && $1 == "flash" { print $2 }')
	if [ -z "$n" ]; then
		echo "pico.sh: $2 does not build for the $part"
		exit 1
	fi
	if [ "$part" = rp2350 ]; then
		echo "$1: $n bytes of flash ($2), at most $(lim "$1") on the RP2350"
		[ "$n" -le "$(lim "$1")" ] || { echo "pico.sh: $1 is over its line"; fail=1; }
	elif [ "$part" = rp2350-riscv ]; then
		echo "$1: $n bytes of flash ($2), at most $(lim "rv_$1") on the RP2350's Hazard3 cores"
		[ "$n" -le "$(lim "rv_$1")" ] || { echo "pico.sh: $1 is over its line"; fail=1; }
	else
		echo "$1: $n bytes of flash ($2; the 256-byte second stage included)"
	fi
done
[ "$fail" -eq 0 ] || exit 1

step "2. blink by copy"
bootsel
blinklog=$logs/blink.board.log
if ! sh "$here/$part/blink.sh" $yes -l "$blinklog"; then
	echo "pico.sh: blink was not confirmed; nothing more is done" >&2
	exit 1
fi
[ -z "$boot" ] || wait "$boot"

step "3. the UART echo"
bootsel
if [ "$dry" -eq 0 ]; then
	cat <<EOF
Wire $board's UART0 to the serial port $port at 3.3 V: GP0 (pin 1, TX) to
the adapter's RX, GP1 (pin 2, RX) to its TX, GND (pin 3) to its GND (a
Raspberry Pi Debug Probe's UART cable: its RX, TX and GND the same way).
Press Enter when it is wired and the drive is there.
EOF
	read -r _
fi
echolog=$logs/echo.board.log
sh "$here/echo.sh" -P "$part" -p "$port" -l "$echolog"
status=$?
[ -z "$boot" ] || wait "$boot"

if [ "$status" -ne 0 ]; then
	echo "pico.sh: the echo did not pass; $echolog holds what the board did"
	exit 1
fi

step "4. the Phase 2 gate: WS2812 on two cores"
wslog=$logs/ws2812.log
gate=
if [ "$dry" -eq 1 ]; then
	bootsel
	sh "$here/ws2812.sh" --dry-run -P "$part" -l "$wslog" || exit 1
	[ -z "$boot" ] || wait "$boot"
	gate=1
elif [ -n "$wsport" ]; then
	echo "Wire a WS2812 strip of 16 LEDs to $board (test/hw/README.md): its DIN to"
	echo "GPIO16 (pin 21) through 330 ohms, its 5 V to VBUS (pin 40), GND to GND;"
	echo "and GPIO4 (pin 6, UART1 TX) to the RX of the serial port $wsport, GND to"
	echo "its GND. Then hold BOOTSEL while plugging the board in."
	sh "$here/ws2812.sh" -P "$part" -p "$wsport" -l "$wslog" || exit 1
	gate=1
else
	echo "pico.sh: no -w PORT: the gate's step is skipped (test/hw/ws2812.sh does it alone)"
fi

step "5. the logs"
if [ "$dry" -eq 1 ]; then
	echo "pico.sh: a dry run: the logs are not the board's ($blinklog, $echolog, $wslog), and are not kept"
else
	echo "Commit the board's logs:"
	echo "    git add test/hw/$part/blink.board.log test/hw/$part/echo.board.log${gate:+ test/hw/$part/ws2812.log}"
	echo "test/hw_pico.sh checks echo.board.log again with check_echo.sh from now on, and"
	echo "test/drivers/ws2812/run.sh checks ws2812.log with check_ws2812.sh."
fi
if [ -n "$gate" ]; then
	echo "pico.sh: $board passed blink, the echo and the gate"
else
	echo "pico.sh: $board passed blink and the echo"
fi
