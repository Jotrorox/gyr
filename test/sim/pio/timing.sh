#!/bin/sh
# The PIO's timing over the VCD (docs/sim_pio.md §10). WS2812: runs ws2812.sim
# (the concept's body: 375 / 875 ns highs) and ws2812_sdk.sim (pico-sdk's
# words: 250 / 875 ns) with --vcd, and checks GPIO16: two words of 24 bits
# that decode to 0xa5c30f and 0x5a3c96, every high within one clk_sys
# cycle (8 ns) of its nominal width, every bit period (rise to rise)
# within 8 ns of 1250 ns, and between the words the line low for at least
# 40 us (the FIFO-empty stall), and low after the second to the end.
# mixed.sim: every GPIO16 edge (the PIO's) 56 ns after the one before,
# though many fall inside the core's stores, and every GPIO25 edge (the
# core's) 48 ns after the one before.
#
#
# Then the programs the PIO engine lowers, loaded by Gyr programs in
# test/program/pio (docs/program.md §15), with the scripts below (here,
# not .sim cases: when main loads a program depends on the code the
# backend makes before it, so what is asserted is relative to the
# program's own edges): ws2812_load.gyr with the WS2812 checks above;
# ws2812_load.gyr again on the RP2350 at 150 MHz (the VCD's times in fs,
# the cycle 6.7 ns, its edges to the nearest ns: within 8 ns too);
# steps.gyr, every edge of a and b at its offset in the 147-cycle pass
# (8 ns cycles at clk_sys); branch.gyr, o's highs and passes on both of
# an if's paths; uart_echo.gyr, "Gyr\n" through uart_rx, main and uart_tx;
# sampler.gyr, two bytes clocked in on scripted pins; handle.gyr, every
# method of the handle without a trap; ws2812_async.gyr against
# ws2812_spin.gyr, sixteen words from async fn main, awaited (the core
# asleep in WFI while the FIFO is full, woken by PIO0_IRQ_0) or spun on
# try_push: the same timeline.
#
#   test/sim/pio/timing.sh GYR ROOT

set -eu
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/sim/pio
tmp=$(mktemp -d "${TMPDIR:-/tmp}/piotiming.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
status=0
part=rp2040

# Runs SIM on HEX (or a program) with the VCD into $tmp/out.vcd; in DIR
# when given, else test/sim/pio.
vcd() {
	(cd "${3:-$dir}" && "$gyr" sim "$1" --std "$root/std" --target "$part" "$2" --vcd "$tmp/out.vcd") \
		>"$tmp/out.txt" 2>&1 || {
		echo "timing.sh: $2: gyr sim failed:"
		cat "$tmp/out.txt"
		return 1
	}
}


check() {
	sim=$1 t0=$2 t1=$3
	vcd "${4:-ws2812.hex}" "$sim" "${5:-}" || return 1
	awk -v name="${sim##*/}" -v t0="$t0" -v t1="$t1" '
	function abs(x) { return x < 0 ? -x : x }
	BEGIN { ns = 1 }
	$1 == "$timescale" { ns = $3 == "fs" ? $2 / 1000000 : $3 == "ps" ? $2 / 1000 : $2 }
	$1 == "$var" && $5 == "GPIO16" { id = $4 }
	/^#/ { now = int((substr($0, 2) + 0) * ns + 0.5); next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1) == "1"
		if (v != lv) {
			if (v) rise[nr++] = now; else fall[nf++] = now
			lv = v
		}
	}
	END {
		end = now
		bad = 0
		if (nr != 48 || nf != 48) { printf "%s: %d rises, %d falls, want 48\n", name, nr, nf; exit 1 }
		word = 0; bits = 0; nw = 0
		hmin0 = hmin1 = pmin = 1e9; hmax0 = hmax1 = pmax = 0
		for (k = 0; k < 48; k++) {
			h = fall[k] - rise[k]
			b = h > (t0 + t1) / 2
			if (b) { if (h < hmin1) hmin1 = h; if (h > hmax1) hmax1 = h }
			else { if (h < hmin0) hmin0 = h; if (h > hmax0) hmax0 = h }
			if (abs(h - (b ? t1 : t0)) > 8) { printf "%s: bit %d high %d ns, want %d +- 8\n", name, k, h, b ? t1 : t0; bad = 1 }
			word = word * 2 + b
			if (k % 24 != 23) {
				p = rise[k + 1] - rise[k]
				if (p < pmin) pmin = p; if (p > pmax) pmax = p
				if (abs(p - 1250) > 8) { printf "%s: bit %d period %d ns, want 1250 +- 8\n", name, k, p; bad = 1 }
			} else {
				words[nw++] = sprintf("%06x", word); word = 0
			}
		}
		gap = rise[24] - fall[23]
		if (gap < 40000) { printf "%s: the gap between the words is %d ns, want >= 40 us low\n", name, gap; bad = 1 }
		if (words[0] != "a5c30f" || words[1] != "5a3c96") { printf "%s: words %s %s, want a5c30f 5a3c96\n", name, words[0], words[1]; bad = 1 }
		if (lv != 0) { printf "%s: the line is not low at the end\n", name; bad = 1 }
		printf "%s: words %s %s; highs %d..%d ns (0), %d..%d ns (1); periods %d..%d ns; low %d ns between the words\n", \
			name, words[0], words[1], hmin0, hmax0, hmin1, hmax1, pmin, pmax, gap
		exit bad
	}' "$tmp/out.vcd"
}

# Every edge of PIN's logic level STEP ns after the one before, but the
# first SKIP intervals.
spacing() {
	awk -v pin="$1" -v step="$2" -v skip="$3" -v name="$4" '
	$1 == "$var" && $5 == pin { id = $4 }
	/^#/ { now = substr($0, 2) + 0; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1) == "1"
		if (!seen) { seen = 1; lv = v; next }
		if (v == lv) next
		lv = v
		n++
		if (n - 1 > skip && now - last != step) {
			printf "%s: %s edge %d at %d ns, %d ns after the last, want %d\n", name, pin, n, now, now - last, step
			bad = 1
		}
		last = now
	}
	END {
		printf "%s: %s %d edges, each %d ns after the last\n", name, pin, n, step
		exit bad || n < 50
	}' "$tmp/out.vcd"
}

check ws2812.sim 375 875 || status=1
check ws2812_sdk.sim 250 875 || status=1
prog=$root/test/program/pio
cat >"$tmp/ws2812_load.sim" <<'EOS'
until 1500us
expect GPIO16 toggles 96
EOS
check "$tmp/ws2812_load.sim" 375 875 ws2812_load.gyr "$prog" || status=1
# The same program on the RP2350 at 150 MHz (6.7 ns cycles), the PIO
# engine's clock divider from its DEVICE.clock (docs/sim_pio.md §11); it
# starts main some 64 ms after reset (its crystal's start-up, docs/hw.md
# §15.4), so 64 ms more.
part=rp2350
cat >"$tmp/ws2812_load_2350.sim" <<'EOS'
until 65500us
expect GPIO16 toggles 96
EOS
check "$tmp/ws2812_load_2350.sim" 375 875 ws2812_load.gyr "$prog" || status=1
part=rp2040

# The edges of PIN in the VCD: "time level" lines.
edges() {
	awk -v pin="$1" '
	$1 == "$var" && $5 == pin { id = $4 }
	/^#/ { now = substr($0, 2) + 0; next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
		v = substr($0, 1, 1) == "1"
		if (seen && v != lv) print now, v
		seen = 1; lv = v
	}' "$tmp/out.vcd"
}

printf 'until 1300us\n' >"$tmp/steps.sim"
if vcd steps.gyr "$tmp/steps.sim" "$prog"; then
	{ edges GPIO2 | sed 's/^/a /'; edges GPIO3 | sed 's/^/b /'; } | sort -n -k2 | awk '
	# a rises at 0, b at 41, a falls at 142, b at 143, a pass is 147 cycles
	$1 == "a" && $3 == 1 { if (t0 && $2 - t0 != 1176) { printf "steps: a pass of %d ns, want 1176\n", $2 - t0; bad = 1 } t0 = $2; n++; next }
	!t0 { next }
	{ off = ($1 == "a" ? 1136 : $3 ? 328 : 1144); if ($2 - t0 != off) { printf "steps: %s %s at %d ns into the pass, want %d\n", $1, $3 ? "rises" : "falls", $2 - t0, off; bad = 1 } }
	END { printf "steps: %d passes, b up 328 ns, a down 1136 ns, b down 1144 ns after a rises, 1176 ns a pass\n", n; exit bad || n < 50 }' || status=1
else
	status=1
fi

printf 'until 1300us\nat 0us: GPIO4 low\nat 1250us: GPIO4 high\n' >"$tmp/branch.sim"
if vcd branch.gyr "$tmp/branch.sim" "$prog"; then
	edges GPIO5 | awk '
	# sel low: high 2 cycles (16 ns) a 19-cycle pass (152 ns); sel high
	# (from 1250 us): 6 (48 ns) of 16 (128 ns)
	$2 == 1 { if (r && h) { p = $1 - r; want = h == 16 ? 152 : 128; if (p != want && !(lh == 16 && h == 48)) { printf "branch: a pass of %d ns after a high of %d, want %d\n", p, h, want; bad = 1 } lh = h } r = $1; next }
	r { h = $1 - r; if (h != 16 && h != 48) { printf "branch: o high %d ns, want 16 or 48\n", h; bad = 1 } if (h == 16) lo++; else hi++; if (h == 16 && hi) { print "branch: the else path after the then path"; bad = 1 } }
	END { printf "branch: %d highs of 16 ns in passes of 152 (sel low), %d of 48 in passes of 128 (sel high)\n", lo, hi; exit bad || lo < 50 || hi < 50 }' || status=1
else
	status=1
fi

cat >"$tmp/uart_echo.sim" <<'EOS'
until 3ms
at 0us: GPIO1 high
at 1500us: uart GPIO1 115200 "Gyr\n"
uart GPIO0 115200
expect uart GPIO0 "Gyr\n"
EOS
if vcd uart_echo.gyr "$tmp/uart_echo.sim" "$prog"; then
	printf '%s\n' 'uart_echo: "Gyr\n" in on GPIO1, out on GPIO0 at 115200 baud'
else
	status=1
fi

{
	printf 'until 1600us\nat 0us: GPIO4 low\nat 0us: GPIO5 low\n'
	t=1300
	for bits in 1 0 1 0 0 1 0 1 0 0 1 1 1 1 0 0; do   # 0xa5, 0x3c, most significant bit first
		[ "$bits" = 1 ] && level=high || level=low
		printf 'at %dus: GPIO5 %s\nat %dus: GPIO4 high\nat %dus: GPIO4 low\n' "$t" "$level" $((t + 3)) $((t + 6))
		t=$((t + 10))
	done
	printf 'expect GPIO8 low at 1370us\nexpect GPIO8 high at 1390us\nexpect GPIO9 low at 1450us\nexpect GPIO9 high at 1470us\n'
} >"$tmp/sampler.sim"
if vcd sampler.gyr "$tmp/sampler.sim" "$prog"; then
	echo "sampler: 0xa5 and 0x3c clocked in on GPIO4/GPIO5, popped by main"
else
	status=1
fi

# handle.gyr: every method of the handle runs without a trap (a trap is a
# reset in the report) and the machine runs.
printf 'until 3ms\n' >"$tmp/handle.sim"
if vcd handle.gyr "$tmp/handle.sim" "$prog"; then
	if grep -q '^reset' "$tmp/out.txt" || ! grep -q '^PIO0 .*sm0' "$tmp/out.txt"; then
		echo "handle: a trap, or the machine did not run:"
		cat "$tmp/out.txt"
		status=1
	else
		echo "handle: every method, no trap; $(grep '^PIO0' "$tmp/out.txt" | tr -s ' ')"
	fi
else
	status=1
fi

# ws2812_async.gyr and ws2812_spin.gyr (docs/program.md §14.2): sixteen
# words from async fn main on the micro executor, awaited / offered by
# try_push. The async one must have taken PIO0_IRQ_0 (its pushes waited
# on the full FIFO) and slept more than 100 us longer than the spinning
# one; both GPIO16 timelines, from their first rise, must be the 384 bits
# of the same sixteen words, no gap between them (the FIFO never ran
# dry), each edge within one clk_sys cycle (8 ns, the divider's phase) of
# the other's.
printf 'until 2ms\n' >"$tmp/feed.sim"
for p in ws2812_async ws2812_spin; do
	if vcd "$p.gyr" "$tmp/feed.sim" "$prog"; then
		awk '$1 == "time" { print $8 } $1 == "exception" { print "irq", $4 }' "$tmp/out.txt" >"$tmp/$p.rep"
		edges GPIO16 | awk '$2 == 1 && t0 == "" { t0 = $1 } t0 != "" { print $1 - t0, $2 }' >"$tmp/$p.edges"
	else
		status=1
	fi
done
if [ -f "$tmp/ws2812_async.edges" ] && [ -f "$tmp/ws2812_spin.edges" ]; then
	paste "$tmp/ws2812_async.edges" "$tmp/ws2812_spin.edges" | awk -v ra="$(tr "\n" " " <"$tmp/ws2812_async.rep")" -v rs="$(tr "\n" " " <"$tmp/ws2812_spin.rep")" '
	function abs(x) { return x < 0 ? -x : x }
	NF != 4 || $2 != $4 { bad = 1; printf "feed: edge %d: %s against %s\n", NR, $1 " " $2, $3 " " $4; exit }
	abs($1 - $3) > 8 { printf "feed: edge %d at %d ns against %d ns\n", NR, $1, $3; bad = 1 }
	$2 == 1 { if (r != "" && abs($1 - r - 1250) > 8) { printf "feed: a bit period of %d ns at %d ns\n", $1 - r, $1; bad = 1 } r = $1; n++ }
	$2 == 0 { h = $1 - r; word = word * 2 + (h > 625); if (n % 24 == 0) { w = w sprintf(" %06x", word); word = 0 } }
	END {
		split(ra, a, " "); split(rs, s, " ")
		if (w != " a5c30f 5a3c96 ff0000 00ff00 0000ff 818181 7e7e7e 123456 c0ffee 0badf0 13579b 2468ac deadbe 111111 eeeeee 000001") { printf "feed: words%s\n", w; bad = 1 }
		if (a[2] != "irq" || a[3] < 1) { print "feed: ws2812_async took no PIO0_IRQ_0"; bad = 1 }
		if (a[1] - s[1] < 12500) { printf "feed: ws2812_async asleep %d cycles, ws2812_spin %d: not 100 us more\n", a[1], s[1]; bad = 1 }
		printf "feed: %d bits, the same sixteen words both ways, no gap; ws2812_async took PIO0_IRQ_0 %d times and slept %d cycles more than ws2812_spin\n", n, a[3], a[1] - s[1]
		exit bad || n != 384
	}' || status=1
else
	status=1
fi

if vcd mixed.hex mixed.sim; then
	spacing GPIO16 56 0 mixed.sim || status=1
	spacing GPIO25 48 0 mixed.sim || status=1
else
	status=1
fi
exit $status
