#!/bin/sh
# The cpu engine against PIO (docs/program.md §17.9), one VCD against the
# other: the concept's WS2812 body run by the cpu engine on the ATmega328P
# simulator (m328p/ws2812_run.gyr, PB0) and by PIO on PART's simulator
# (test/program/pio/ws2812_load.gyr, GPIO16; PART is rp2040, the default,
# or rp2350), then by the cpu engine on PART itself (PART/ws2812_run.gyr,
# GPIO16, engine = "cpu": at 125 MHz on the RP2040, 150 MHz on the
# RP2350). Each run pushes the words 0xa5c30f00 and 0x5a3c9600 80 us
# apart. Checked: both words decode to 0xa5c30f and 0x5a3c96 (a high over
# 625 ns is a 1), every high time and every bit period (rise to rise)
# within the contract's tolerance of the PIO run's (one core cycle of the
# slower side: 62.5 ns at 16 MHz), and the
# line low between the words for at least 40 us. Then m328p/sampler_run.gyr,
# an input body, with two bytes clocked in by a script.
#
#   test/program/cpu/compare.sh GYR ROOT [PART]

set -eu
gyr=$1
root=$(cd "$2" && pwd)
part=${3:-rp2040}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/program/cpu
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cpucompare.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
status=0

# run DIR PROG OUT [ARGS...]: gyr sim PROG in DIR, its VCD into OUT.
# A run on the RP2350 (its directory's project, or --target rp2350) gets
# 64 ms more: main starts that much later there (the crystal's start-up,
# docs/hw.md §15.4), and the comparisons are of each run's own edges.
run() {
	d=$1 p=$2 o=$3
	shift 3
	u=3
	case "$d $*" in *rp2350*) late=64 ;; *) late=0 ;; esac
	grep -q '^device = "rp2350"' "$d/gyr.toml" 2>/dev/null && late=64
	n=$#
	i=0
	while [ "$i" -lt "$n" ]; do
		a=$1
		shift
		i=$((i + 1))
		if [ "$a" = --until ] && [ "$i" -lt "$n" ]; then
			u=${1%ms}
			shift
			i=$((i + 1))
			continue
		fi
		set -- "$@" "$a"
	done
	(cd "$d" && "$gyr" sim "$p" --std "$root/std" --until "$((u + late))ms" --vcd "$o" "$@") >"$tmp/out.txt" 2>&1 || {
		echo "compare.sh: $p: gyr sim failed:"
		cat "$tmp/out.txt"
		return 1
	}
}

# highs VCD SIGNAL: one line per high: rise and fall in ns.
highs() {
	awk -v sig="$2" '
	$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
		mul = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
	$1 == "$var" && $5 == sig { id = $4 }
	/^#/ { now = substr($0, 2) * mul; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1)
		if (v == "1" && lv != "1") r = now
		if (v != "1" && lv == "1") printf "%.1f %.1f\n", r, now
		lv = v
	}' "$1"
}

run "$dir/m328p" ws2812_run.gyr "$tmp/avr.vcd" || exit 1
run "$root/test/program/pio" ws2812_load.gyr "$tmp/pio.vcd" --target "$part" || exit 1
run "$dir/$part" ws2812_run.gyr "$tmp/rp2.vcd" || exit 1
highs "$tmp/avr.vcd" PB0 >"$tmp/avr.txt"
highs "$tmp/pio.vcd" GPIO16 >"$tmp/pio.txt"
highs "$tmp/rp2.vcd" GPIO16 >"$tmp/rp2.txt"

# compare NAME A B: A's timeline against B's (the PIO run).
compare() {
	paste -d ' ' "$2" "$3" | awk -v name="$1" -v tol=62.5 '
	function abs(x) { return x < 0 ? -x : x }
	NF != 4 { printf "%s: %d highs against the PIO run'"'"'s %d\n", name, NR - 1, NR - 1; bad = 1; exit 1 }
	{
		ra[NR] = $1; fa[NR] = $2; rb[NR] = $3; fb[NR] = $4
	}
	END {
		if (bad) exit 1
		if (NR != 48) { printf "%s: %d highs, want 48\n", name, NR; exit 1 }
		for (k = 1; k <= 48; k++) {
			ha = fa[k] - ra[k]; hb = fb[k] - rb[k]
			ba = ha > 625; bb = hb > 625
			if (ba != bb) { printf "%s: bit %d is %d, the PIO run'"'"'s %d\n", name, k - 1, ba, bb; exit 1 }
			wa = wa * 2 + ba
			if (k % 24 == 0) { word[k / 24] = wa; wa = 0 }
			d = abs(ha - hb); if (d > dh) dh = d
			if (d > tol) { printf "%s: bit %d high %.1f ns, the PIO run'"'"'s %.1f\n", name, k - 1, ha, hb; exit 1 }
			if (k % 24 != 0) {
				pa = ra[k + 1] - ra[k]; pb = rb[k + 1] - rb[k]
				d = abs(pa - pb); if (d > dp) dp = d
				if (d > tol) { printf "%s: bit %d period %.1f ns, the PIO run'"'"'s %.1f\n", name, k - 1, pa, pb; exit 1 }
			}
		}
		gap = ra[25] - fa[24]
		if (word[1] != 10863375 || word[2] != 5913750)   # 0xa5c30f, 0x5a3c96 { printf "%s: words %06x %06x\n", name, word[1], word[2]; exit 1 }
		if (gap < 40000) { printf "%s: low for %.0f ns between the words, want 40 us\n", name, gap; exit 1 }
		printf "%s: 0x%06x 0x%06x, every high within %.1f ns and every period within %.1f ns of the PIO run'"'"'s (tolerance %.1f), low %.1f us between the words\n", name, word[1], word[2], dh, dp, tol, gap / 1000
	}' || return 1
}

compare "cpu engine, atmega328p at 16 MHz, against PIO on $part" "$tmp/avr.txt" "$tmp/pio.txt" || status=1
mhz=125
[ "$part" = rp2350 ] && mhz=150
compare "cpu engine, $part at $mhz MHz, against PIO on $part" "$tmp/rp2.txt" "$tmp/pio.txt" || status=1

# widths NAME A B N TOL: A's highs against B's (the PIO run): N of each,
# every high's length within TOL ns of the PIO's.
widths() {
	paste -d ' ' "$2" "$3" | awk -v name="$1" -v n="$4" -v tol="$5" '
	function abs(x) { return x < 0 ? -x : x }
	NF != 4 { printf "%s: the highs differ in number from the PIO run'"'"'s\n", name; bad = 1; exit 1 }
	{ d = abs(($2 - $1) - ($4 - $3)); if (d > dh) dh = d
	  if (d > tol) { printf "%s: high %d is %.1f ns, the PIO run'"'"'s %.1f\n", name, NR, $2 - $1, $4 - $3; bad = 1; exit 1 } }
	END {
		if (bad) exit 1
		if (NR != n) { printf "%s: %d highs, want %d\n", name, NR, n; exit 1 }
		printf "%s: %d highs, each within %.1f ns of the PIO run'"'"'s (tolerance %.1f)\n", name, n, dh, tol
	}' || return 1
}

# bus VCD S0 S1 S2 S3: "time value" at each change of the four pins'
# number (S0 its bit 0).
bus() {
	awk -v s0="$2" -v s1="$3" -v s2="$4" -v s3="$5" '
	$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
		mul = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
	$1 == "$var" { if ($5 == s0) id[$4] = 0; if ($5 == s1) id[$4] = 1; if ($5 == s2) id[$4] = 2; if ($5 == s3) id[$4] = 3 }
	function flush() { v = 0; for (k = 0; k < 4; k++) if (b[k] == "1") v += 2 ^ k
		if (seen && v != lv) printf "%.1f %d\n", now, v; lv = v }
	/^#/ { flush(); now = substr($0, 2) * mul; seen = 1; next }
	{ c = substr($0, 1, 1); r = substr($0, 2); if (r in id) b[id[r]] = c }
	END { flush() }' "$1"
}

# nibbles NAME A B TOL: A's bus values against B's (the PIO run): the
# sixteen nibbles 1..15, 0 in order, each change within TOL ns of the PIO's
# offset from its word's first.
nibbles() {
	paste -d ' ' "$2" "$3" | awk -v name="$1" -v tol="$4" '
	function abs(x) { return x < 0 ? -x : x }
	NF != 4 { printf "%s: the values differ in number from the PIO run'"'"'s\n", name; bad = 1; exit 1 }
	{
		want = NR % 16
		if ($2 != want || $4 != want) { printf "%s: change %d is %d (PIO %d), want %d\n", name, NR, $2, $4, want; bad = 1; exit 1 }
		if (NR == 1 || NR == 9) { a0 = $1; b0 = $3 }
		d = abs(($1 - a0) - ($3 - b0)); if (d > dm) dm = d
		if (d > tol) { printf "%s: nibble %d at %.1f ns into its word, the PIO run'"'"'s %.1f\n", name, NR, $1 - a0, $3 - b0; bad = 1; exit 1 }
	}
	END {
		if (bad) exit 1
		if (NR != 16) { printf "%s: %d values, want 16\n", name, NR; exit 1 }
		printf "%s: 1..15, 0, every value within %.1f ns of the PIO run'"'"'s (tolerance %.1f)\n", name, dm, tol
	}' || return 1
}

# A computed value to a group of four pins (docs/program.md §17.3):
# pio/nibbles.gyr's body, the nibbles of two words top first, 5 us each.
run "$root/test/program/pio" nibbles.gyr "$tmp/pio_nib.vcd" --target "$part" || exit 1
run "$dir/m328p" nibbles_run.gyr "$tmp/avr_nib.vcd" || exit 1
run "$dir/$part/nibbles" nibbles_run.gyr "$tmp/rp2_nib.vcd" || exit 1
bus "$tmp/pio_nib.vcd" GPIO16 GPIO17 GPIO18 GPIO19 >"$tmp/pio_nib.txt"
bus "$tmp/avr_nib.vcd" PB0 PB1 PB2 PB3 >"$tmp/avr_nib.txt"
bus "$tmp/rp2_nib.vcd" GPIO16 GPIO17 GPIO18 GPIO19 >"$tmp/rp2_nib.txt"
nibbles "four pins, cpu engine on the atmega328p" "$tmp/avr_nib.txt" "$tmp/pio_nib.txt" 62.5 || status=1
nibbles "four pins, cpu engine on the $part" "$tmp/rp2_nib.txt" "$tmp/pio_nib.txt" 8 || status=1
# The RP2350's third block (docs/program.md §14.5): the same body pinned to
# PIO2 ([program.nibbles] block = 2), its words awaited from async fn main
# (a full FIFO waits on PIO2_IRQ_0) and fed by DMA (DREQ 16).
if [ "$part" = rp2350 ]; then
	run "$root/test/program/pio/block2" nibbles2.gyr "$tmp/pio2_nib.vcd" || exit 1
	run "$root/test/program/pio/block2" dma2.gyr "$tmp/pio2_dma.vcd" || exit 1
	bus "$tmp/pio2_nib.vcd" GPIO16 GPIO17 GPIO18 GPIO19 | head -16 >"$tmp/pio2_nib.txt"
	bus "$tmp/pio2_dma.vcd" GPIO16 GPIO17 GPIO18 GPIO19 >"$tmp/pio2_dma.txt"
	nibbles "PIO2, words awaited" "$tmp/pio2_nib.txt" "$tmp/pio_nib.txt" 0 || status=1
	nibbles "PIO2, words by DMA" "$tmp/pio2_dma.txt" "$tmp/pio_nib.txt" 0 || status=1
fi

# Flags from the CPU (docs/program.md §4): pio/irq_cpu.gyr's body, which
# waits for flag 0 (irq_set) and at `irq wait 1` until flag 1 is cleared
# (irq_clear): six highs of 5 and 10 us on every engine.
run "$root/test/program/pio" irq_cpu.gyr "$tmp/pio_irq.vcd" --target "$part" || exit 1
run "$dir/m328p" irq_run.gyr "$tmp/avr_irq.vcd" || exit 1
run "$dir/$part/irq" irq_run.gyr "$tmp/rp2_irq.vcd" || exit 1
highs "$tmp/pio_irq.vcd" GPIO16 >"$tmp/pio_irq.txt"
highs "$tmp/avr_irq.vcd" PB0 >"$tmp/avr_irq.txt"
highs "$tmp/rp2_irq.vcd" GPIO16 >"$tmp/rp2_irq.txt"
awk 'NR % 2 == 1 && ($2 - $1 < 4990 || $2 - $1 > 5010) { print "pio irq_cpu: high " NR " is " $2 - $1 " ns, want 5000"; exit 1 }
     NR % 2 == 0 && ($2 - $1 < 9990 || $2 - $1 > 10010) { print "pio irq_cpu: high " NR " is " $2 - $1 " ns, want 10000"; exit 1 }' \
	"$tmp/pio_irq.txt" || status=1
widths "flags from the CPU, cpu engine on the atmega328p" "$tmp/avr_irq.txt" "$tmp/pio_irq.txt" 6 62.5 || status=1
widths "flags from the CPU, cpu engine on the $part" "$tmp/rp2_irq.txt" "$tmp/pio_irq.txt" 6 8 || status=1

# frames VCD SIGNAL BAUD: one line per UART frame: its byte, then each
# edge's offset in ns from the frame's start bit, up to its stop bit.
frames() {
	awk -v sig="$2" -v baud="$3" '
	$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
		mul = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
	$1 == "$var" && $5 == sig { id = $4 }
	/^#/ { now = substr($0, 2) * mul; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1); if (v == lv || (v != "0" && v != "1")) { lv = v; next }
		e[++ne] = now; l[ne] = v; lv = v
	}
	END {
		bit = 1e9 / baud; i = 2
		while (i <= ne) {
			if (l[i] != "0" || l[i - 1] != "1") { i++; continue }
			t0 = e[i]; byte = 0; out = ""
			for (k = 0; k < 8; k++) {
				tm = t0 + (k + 1.5) * bit; lev = 0
				for (j = i; j <= ne && e[j] <= tm; j++) lev = l[j]
				if (lev == "1") byte += 2 ^ k
			}
			for (j = i + 1; j <= ne && e[j] < t0 + 9.5 * bit; j++) out = out sprintf(" %.1f", e[j] - t0)
			printf "%d%s\n", byte, out
			i = j
		}
	}' "$1"
}

# uart NAME A B TOL: A's frames against B's (the PIO run): the same bytes,
# each edge within TOL ns of the PIO's offset from the start bit.
uart() {
	paste -d '|' "$2" "$3" | awk -F '|' -v name="$1" -v tol="$4" '
	function abs(x) { return x < 0 ? -x : x }
	{
		na = split($1, a, " "); nb = split($2, b, " ")
		if (na != nb || a[1] != b[1]) { printf "%s: frame %d is %s, the PIO run'"'"'s %s\n", name, NR, $1, $2; bad = 1; exit 1 }
		text = text sprintf("%c", a[1] + 0)
		for (k = 2; k <= na; k++) { d = abs(a[k] - b[k]); if (d > dm) dm = d
			if (d > tol) { printf "%s: frame %d edge %d at %.1f ns, the PIO run'"'"'s %.1f\n", name, NR, k - 1, a[k], b[k]; bad = 1; exit 1 } }
	}
	END {
		if (bad) exit 1
		if (NR != 4 || text != "Hi!\n") { printf "%s: %d frames, want \"Hi!\\n\"\n", name, NR; exit 1 }
		printf "%s: \"Hi!\\n\" at 4800 baud, every edge within %.1f ns of the PIO run'"'"'s (tolerance %.0f)\n", name, dm, tol
	}' || return 1
}

# set_clock at run time (docs/program.md §17.11.7): pio/clock.gyr's
# 9600-baud transmitter with its clock halved before its first word, by
# CLKDIV on PIO and by the rescaled step table of the cpu engine in isr
# mode: "Hi!\n" at 4800 baud from all three.
run "$root/test/program/pio" clock.gyr "$tmp/pio_clk.vcd" --target "$part" --until 15ms || exit 1
run "$dir/isr" clock_run.gyr "$tmp/avr_clk.vcd" --until 15ms || exit 1
run "$dir/$part/clock" clock_run.gyr "$tmp/rp2_clk.vcd" --until 15ms || exit 1
frames "$tmp/pio_clk.vcd" GPIO16 4800 >"$tmp/pio_clk.txt"
frames "$tmp/avr_clk.vcd" PB0 4800 >"$tmp/avr_clk.txt"
frames "$tmp/rp2_clk.vcd" GPIO16 4800 >"$tmp/rp2_clk.txt"
uart "set_clock, cpu engine in isr mode on the atmega328p" "$tmp/avr_clk.txt" "$tmp/pio_clk.txt" 10000 || status=1
uart "set_clock, cpu engine in isr mode on the $part" "$tmp/rp2_clk.txt" "$tmp/pio_clk.txt" 3500 || status=1

# The input body: 0xa5 and 0x3c clocked in on PB0 (clk) and PB1 (din),
# 10 us a bit, the second byte 200 us after the first (the CPU takes the
# first between the bursts, docs/program.md §17.4).
{
	printf 'until 1800us\nat 0us: PB0 low\nat 0us: PB1 low\n'
	t=1300 i=0
	for bits in 1 0 1 0 0 1 0 1 0 0 1 1 1 1 0 0; do
		[ "$bits" = 1 ] && level=high || level=low
		printf 'at %dus: PB1 %s\nat %dus: PB0 high\nat %dus: PB0 low\n' "$t" "$level" $((t + 3)) $((t + 6))
		t=$((t + 10)) i=$((i + 1))
		[ $i = 8 ] && t=1500
	done
	printf 'expect PB2 low at 1290us\nexpect PB2 high at 1450us\nexpect PB3 low at 1570us\nexpect PB3 high at 1650us\n'
} >"$tmp/sampler.sim"
if (cd "$dir/m328p" && "$gyr" sim sampler_run.gyr --std "$root/std" "$tmp/sampler.sim") >"$tmp/out.txt" 2>&1; then
	echo "sampler: 0xa5 and 0x3c clocked in on PB0/PB1 by the cpu engine, popped by main"
else
	echo "compare.sh: sampler_run.gyr:"
	cat "$tmp/out.txt"
	status=1
fi
exit $status
