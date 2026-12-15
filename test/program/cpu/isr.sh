#!/bin/sh
# The cpu engine's isr mode on a part's simulator (docs/program.md §17.11):
# PART is m328p (the default: test/program/cpu/isr/), rp2040 or rp2350
# (isr/PART/).
#
#   uart_tx.gyr  a 9600-baud transmitter, each bit a step of the timer's
#               interrupt, with a blink task: the text decoded; every edge
#               of each frame within the tolerance of its ideal time from
#               the frame's start bit (one timer tick and the allowance for
#               other interrupts: 10 us on the ATmega328P, 3.5 us on the
#               RP2 parts); the core asleep for much of the transmission
#               (at least 35 % on the ATmega328P at 16 MHz, where a step
#               costs some 650 cycles of the 1667 of a bit, 90 % on the RP2
#               parts); the blink task's pin toggling every millisecond
#               meanwhile; and gyr sim --profile
#               against gyr timing.
#   echo.gyr     a receiver and a transmitter in isr mode at once, on the
#               timer's two channels (2400 baud on the ATmega328P, 9600 on
#               the RP2 parts): a script's UART echoed back.
#
#   test/program/cpu/isr.sh GYR ROOT [PART]

set -eu
gyr=$1
root=$(cd "$2" && pwd)
part=${3:-m328p}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
if [ "$part" = m328p ]; then
	dir=$root/test/program/cpu/isr edir=$root/test/program/cpu/isr tx=PB1 rx=PB0 led=PB5 ebaud=2400 tol=10000 share=35
else
	dir=$root/test/program/cpu/isr/$part edir=$root/test/program/cpu/isr/$part/echo tx=GPIO1 rx=GPIO0 led=GPIO25 ebaud=9600 tol=3500 share=90
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cpuisr.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
status=0
text='Gyr at 9600 baud\n'
# how much later main starts than the scripts assume, in µs: the RP2350's
# crystal's start-up (docs/hw.md §15.4); its scripts are moved that much
late=0
[ "$part" != rp2350 ] || late=63168

# sim PROG SCRIPT OUT [ARGS...]: gyr sim in dir (or D=edir); its report into OUT.
sim() {
	p=$1 s=$2 o=$3
	shift 3
	(cd "${D:-$dir}" && "$gyr" sim "$p" "$s" --std "$root/std" "$@") >"$o" 2>&1 || {
		echo "isr.sh: $part: $p: gyr sim failed:"
		cat "$o"
		return 1
	}
}

# edges VCD SIGNAL: one line per change of SIGNAL: time in ns and level.
edges() {
	awk -v sig="$2" '
	$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
		mul = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
	$1 == "$var" && $5 == sig { id = $4 }
	/^#/ { now = substr($0, 2) * mul; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1); if (v != lv) printf "%.1f %s\n", now, v; lv = v
	}' "$1"
}

# The transmitter.
printf 'until 30ms\nuart %s 9600\nexpect uart %s "%s"\n' "$tx" "$tx" "$text" |
	sh "$root/test/sim_shift.sh" "$late" >"$tmp/tx.sim"
sim uart_tx.gyr "$tmp/tx.sim" "$tmp/tx.txt" --vcd "$tmp/tx.vcd" || exit 1
edges "$tmp/tx.vcd" "$tx" >"$tmp/tx.edges"
edges "$tmp/tx.vcd" "$led" >"$tmp/led.edges"
# frames: a falling edge 1.5 ms on or later, while idle, starts one; every
# edge of it must be a whole number of bits from its start
awk -v tol="$tol" -v name="$part" -v late="$late" '
	BEGIN { bit = 1e9 / 9600 }
	$1 < 1500000 + late * 1000 { prev = $2; next }
	{
		t = $1
		if (!inframe) {
			if ($2 != "0" || prev != "1") { prev = $2; next }
			inframe = 1; t0 = t; frames++; if (!first) first = t
			prev = $2
			next
		}
		k = int((t - t0) / bit + 0.5)
		if (k >= 10) {
			# the stop bit ended at the next frame start
			if ($2 == "0") { t0 = t; frames++; next }
		}
		d = t - t0 - k * bit; if (d < 0) d = -d
		if (d > worst) worst = d
		if (d > tol) { printf "isr.sh: %s: an edge at %.1f ns is %.1f ns off bit %d of the frame from %.1f ns\n", name, t, d, k, t0; bad = 1 }
		if ($2 == "1") last = t
	}
	END {
		if (bad) exit 1
		printf "%d %.0f %.0f %.1f\n", frames, first, last + bit, worst
	}' "$tmp/tx.edges" >"$tmp/frames" || status=1
read -r frames first last worst <"$tmp/frames"
if [ "$frames" != 17 ]; then
	echo "isr.sh: $part: $frames frames, want 17"
	status=1
fi
# asleep from the first start bit to the end of the last stop bit
asleep() {
	printf 'until %sns\n' "$1" >"$tmp/a.sim"
	sim uart_tx.gyr "$tmp/a.sim" "$tmp/a.txt" || exit 1
	awk '$1 == "time" { print $2, $8 }' "$tmp/a.txt"
}
set -- $(asleep "$first") $(asleep "$last")
pct=$(awk -v c1="$1" -v a1="$2" -v c2="$3" -v a2="$4" 'BEGIN { printf "%d", 100 * (a2 - a1) / (c2 - c1) }')
if [ "$pct" -lt "$share" ]; then
	echo "isr.sh: $part: the core asleep $pct % of the transmission, want $share %"
	status=1
fi
blinks=$(awk -v a="$first" -v b="$last" '$1 >= a && $1 < b' "$tmp/led.edges" | wc -l | tr -d ' ')
want=$(awk -v a="$first" -v b="$last" 'BEGIN { printf "%d", (b - a) / 1000000 - 2 }')
if [ "$blinks" -lt "$want" ]; then
	echo "isr.sh: $part: the blink task toggled $led $blinks times in the transmission, want $want"
	status=1
fi
# gyr sim --profile against gyr timing, on every part: the routine is
# one call of its caller (on Thumb entered by blx into its SRAM copy, left
# by pop {pc}; docs/stack.md §11), and the run must leave no frame open
# (the profile follows at most CMS_MAX_PROFILE_DEPTH nested calls)
sim uart_tx.gyr "$tmp/tx.sim" "$tmp/prof.txt" --profile || exit 1
if ! grep -q ' 0 differ; .* 0 outside' "$tmp/prof.txt" || grep -q 'error' "$tmp/prof.txt"; then
	echo "isr.sh: $part: gyr sim --profile disagrees with gyr timing:"
	grep '^timing\|error' "$tmp/prof.txt"
	status=1
fi
if [ "$part" != m328p ] && ! grep -q 'the cpu engine'"'"'s routine)' "$tmp/prof.txt"; then
	echo "isr.sh: $part: the profile does not show the routine's calls"
	status=1
fi
prof=", the profile as gyr timing"
[ $status = 0 ] && printf 'uart_tx: "Gyr at 9600 baud\\n" in %s frames, every edge within %s ns of its time (tolerance %s), the core asleep %s %% of the transmission, %s blinks meanwhile%s\n' "$frames" "$worst" "$tol" "$pct" "$blinks" "$prof"

# The echo: a receiver and a transmitter in isr mode at once.
printf 'until 40ms\nat 0us: %s high\nat 2ms: uart %s %s "Hi!\\n"\nuart %s %s\nexpect uart %s "Hi!\\n"\n' \
	"$rx" "$rx" "$ebaud" "$tx" "$ebaud" "$tx" | sh "$root/test/sim_shift.sh" "$late" >"$tmp/echo.sim"
if D=$edir sim echo.gyr "$tmp/echo.sim" "$tmp/echo.txt"; then
	printf 'echo: "Hi!\\n" at %s baud from %s back on %s, both programs in isr mode\n' "$ebaud" "$rx" "$tx"
else
	status=1
fi
exit $status
