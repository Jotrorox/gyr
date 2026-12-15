#!/bin/sh
# Affine DMA's Done lines on the simulator (docs/dma.md §9), on each part
# of PARTS (the RP2040 and the RP2350) and, where it says so, on both
# executors:
#
# - uart_tx.gyr: the message decoded on GPIO0 at 115200 baud; over the
#   VCD, core 0 asleep from within 20 us of the first start bit (main
#   finishing start() and reaching the executor's WFI) until the transfer
#   is done, when the 78th byte enters the TX FIFO: the FIFO took 32 and
#   the transmitter one at the start, so that is 45 frames (450 bit
#   periods at 115200 baud, 3.906 ms) after the first start bit, and the
#   sleep lasts at least that long less those 20 us; the trace shows it
#   woken by DMA_IRQ_0, the run's only exception;
# - uart_rx.gyr, timeout.gyr, copy.gyr with their .run.sim scripts;
# - ws2812.gyr against test/program/pio/ws2812_spin.gyr: GPIO16's timeline
#   edge for edge, within one clk_sys cycle, the same 384 bits, no gap
#   between the words, and the DMA's run asleep;
# - model/regs.gyr and model/sniff.gyr under gyr test (the register-level
#   cases; the sniffer's CRC modes against the CRC catalogue);
# - uart_tx.gyr profiled: gyr stack's bound and gyr timing's cycles hold;
# - the write hook: uart_rx.gyr built with --debug runs silent; with a side
#   table that marks its buffer as freed, the DMA's writes into it are hits;
# - test/dma/hooks.sh: the cache hooks called where docs/dma.md §5 says.
#
#   test/dma/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/dma.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
dir=$root/test/dma
cd "$dir" || exit 2
PARTS="rp2040 rp2350"
status=0
fail() { echo "dma: $*"; status=1; }

# The levels of SIGNAL in VCD: "time level" lines, in ns.
levels() {
	awk -v sig="$1" '
	$1 == "$timescale" { ns = $3 == "fs" ? $2 / 1000000 : $3 == "ps" ? $2 / 1000 : $2 }
	$1 == "$var" && $5 == sig { id = $4 }
	/^#/ { now = int((substr($0, 2) + 0) * ns + 0.5); next }
	id != "" && length($0) == 1 + length(id) && substr($0, 2) == id { print now, substr($0, 1, 1) }' "$2"
}

# A script for PART: on the RP2350, which starts main 63168 us later (its
# crystal's start-up, docs/hw.md §15.4), its times moved that much.
scr() {
	if [ "$1" = rp2350 ]; then
		sh "$root/test/sim_shift.sh" 63168 <"$2" >"$tmp/shifted.$2"
		echo "$tmp/shifted.$2"
	else
		echo "$2"
	fi
}

for part in $PARTS; do
	for ex in full micro; do
		out=$tmp/tx.txt
		if ! "$gyr" sim uart_tx.gyr "$(scr "$part" uart_tx.run.sim)" --target "$part" --exec "$ex" --vcd "$tmp/tx.vcd" \
			>"$out" 2>&1; then
			fail "$part/$ex: uart_tx.gyr's run failed:"; cat "$out"; continue
		fi
		"$gyr" sim uart_tx.gyr "$(scr "$part" uart_tx.run.sim)" --target "$part" --exec "$ex" --trace 2>/dev/null |
			grep -E 'wake \(|dma channel' >"$tmp/trace.txt"
		levels GPIO0 "$tmp/tx.vcd" >"$tmp/gpio0"
		levels sleep0 "$tmp/tx.vcd" >"$tmp/sleep"
		exc=$(awk '$1 == "exception" { print $4 }' "$out")
		awk -v name="$part/$ex" -v exc="$exc" -v trace="$(tr '\n' '|' <"$tmp/trace.txt")" '
		FILENAME ~ /gpio0$/ { if ($2 == "0" && first == "") first = $1; next }
		$2 == "1" { s = $1; next }
		$2 == "0" && s != "" { if ($1 - s > long) { long = $1 - s; from = s; to = $1 } s = "" }
		END {
			frame = 10 * 1e9 / 115200; want = 45 * frame
			bad = 0
			if (first == "" || from < first || from - first > 20000) { printf "%s: not asleep within 20 us of the first start bit\n", name; bad = 1 }
			if (long < want - 20000) { printf "%s: asleep %d ns, want >= %d\n", name, long, want - 20000; bad = 1 }
			at = (to - first) / frame
			if (at < 44.99 || at > 45.1) { printf "%s: woken %.3f frames after the first start bit, want 45\n", name, at; bad = 1 }
			if (exc != 1 || trace !~ /wake \(IRQ[0-9]+ DMA_IRQ_0\)/) { printf "%s: not woken by DMA_IRQ_0 (%s exceptions; %s)\n", name, exc, trace; bad = 1 }
			printf "%s: uart_tx asleep %.3f ms from %.1f us after the first start bit (>= %.3f ms), woken by DMA_IRQ_0 %.3f frames after it\n", \
				name, long / 1e6, (from - first) / 1e3, (want - 20000) / 1e6, at
			exit bad
		}' "$tmp/gpio0" "$tmp/sleep" || status=1
		grep -q '^expect    2 met$' "$out" || { fail "$part/$ex: uart_tx.run.sim:"; grep 'error\|expect' "$out"; }
	done

	for p in uart_rx timeout copy; do
		if "$gyr" sim "$p.gyr" "$(scr "$part" "$p.run.sim")" --target "$part" >"$tmp/out.txt" 2>&1 &&
			grep -q '^expect    2 met$' "$tmp/out.txt"; then
			echo "$part: $p.run.sim: $(grep '^DMA' "$tmp/out.txt" | tr -s ' ')"
		else
			fail "$part: $p.run.sim:"; cat "$tmp/out.txt"
		fi
	done

	printf 'until 2ms\n' >"$tmp/feed0.sim"
	sh "$root/test/sim_shift.sh" "$([ "$part" = rp2350 ] && echo 63168 || echo 0)" <"$tmp/feed0.sim" >"$tmp/feed.sim"
	for p in "$dir/ws2812.gyr" "$root/test/program/pio/ws2812_spin.gyr"; do
		n=${p##*/}
		(cd "${p%/*}" && "$gyr" sim "$n" "$tmp/feed.sim" --target "$part" --exec micro --vcd "$tmp/$n.vcd") \
			>"$tmp/$n.txt" 2>&1 || { fail "$part: $n's run failed:"; cat "$tmp/$n.txt"; }
		levels GPIO16 "$tmp/$n.vcd" | awk 'NR > 1 && $2 == 1 && t0 == "" { t0 = $1 } t0 != "" && $2 != lv { print $1 - t0, $2 } { lv = $2 }' >"$tmp/$n.edges"
	done
	asleep_dma=$(awk '$1 == "time" { print $8 }' "$tmp/ws2812.gyr.txt")
	paste "$tmp/ws2812.gyr.edges" "$tmp/ws2812_spin.gyr.edges" | awk -v name="$part" -v asleep="$asleep_dma" '
	function abs(x) { return x < 0 ? -x : x }
	NF != 4 || $2 != $4 { printf "%s: ws2812 edge %d: %s against %s\n", name, NR, $1 " " $2, $3 " " $4; bad = 1; exit }
	abs($1 - $3) > 8 { printf "%s: ws2812 edge %d at %d ns against %d ns\n", name, NR, $1, $3; bad = 1 }
	$2 == 1 { if (r != "" && abs($1 - r - 1250) > 8) { printf "%s: a bit period of %d ns at %d ns\n", name, $1 - r, $1; bad = 1 } r = $1; n++ }
	$2 == 0 { h = $1 - r; word = word * 2 + (h > 625); if (n % 24 == 0) { w = w sprintf(" %06x", word); word = 0 } }
	END {
		if (w != " a5c30f 5a3c96 ff0000 00ff00 0000ff 818181 7e7e7e 123456 c0ffee 0badf0 13579b 2468ac deadbe 111111 eeeeee 000001") { printf "%s: ws2812 words%s\n", name, w; bad = 1 }
		if (asleep < 50000) { printf "%s: ws2812.gyr asleep %d cycles\n", name, asleep; bad = 1 }
		printf "%s: ws2812 by DMA: %d bits, ws2812_spin.gyr'"'"'s sixteen words edge for edge, no gap; asleep %d cycles\n", name, n, asleep
		exit bad || n != 384
	}' || status=1

	if "$gyr" test model/regs.gyr --target "$part" >"$tmp/regs.txt" 2>&1; then
		echo "$part: $(grep '^result' "$tmp/regs.txt" | tr -s ' ') (model/regs.gyr)"
	else
		fail "$part: model/regs.gyr:"; cat "$tmp/regs.txt"
	fi
	if "$gyr" test model/sniff.gyr --target "$part" >"$tmp/sniff.txt" 2>&1; then
		echo "$part: $(grep '^result' "$tmp/sniff.txt" | tr -s ' ') (model/sniff.gyr)"
	else
		fail "$part: model/sniff.gyr:"; cat "$tmp/sniff.txt"
	fi

	"$gyr" sim uart_tx.gyr "$(scr "$part" uart_tx.run.sim)" --target "$part" --profile >"$tmp/prof.txt" 2>&1 || fail "$part: the profiled run failed"
	if grep -q '^bound     stack' "$tmp/prof.txt" && grep -q '^timing    .* 0 differ; .* 0 outside$' "$tmp/prof.txt"; then
		echo "$part: profile: $(grep '^bound' "$tmp/prof.txt" | tr -s ' '); $(grep '^timing' "$tmp/prof.txt" | tr -s ' ')"
	else
		fail "$part: the profile disagrees with gyr stack or gyr timing:"; grep 'bound\|timing\|error' "$tmp/prof.txt"
	fi

	cp uart_rx.gyr "$tmp/"
	cp "$(scr "$part" uart_rx.run.sim)" "$tmp/uart_rx.run.sim"
	if (cd "$tmp" && "$gyr" build uart_rx.gyr --target "$part" --sim --debug -o rx.hex >/dev/null &&
		"$gyr" sim rx.hex uart_rx.run.sim --target "$part" >hook.txt 2>&1); then
		if grep -q 'hits region' "$tmp/hook.txt"; then
			fail "$part: the write hook fired on uart_rx.gyr:"; grep 'hits' "$tmp/hook.txt" | head -3
		else
			echo "$part: write hook silent on uart_rx.gyr (--debug)"
		fi
		line=$("$gyr" size uart_rx.gyr --target "$part" | awk '$3 == "@LINE" { print $2 }')
		printf 'version 1\nregion 0x10000000 0x10100000 %s %s LINE, as if freed\n' "$line" \
			"$(printf '0x%x' $((line + 8)))" >"$tmp/freed.regions"
		(cd "$tmp" && "$gyr" sim rx.hex uart_rx.run.sim --target "$part" --regions freed.regions) >"$tmp/hit.txt" 2>&1
		hits=$(grep -c 'hits region .LINE, as if freed' "$tmp/hit.txt")
		if [ "$hits" -ge 8 ]; then
			echo "$part: write hook: $hits hits in LINE marked freed, the DMA's eight writes among them"
		else
			fail "$part: write hook: $hits hits in LINE marked freed, want >= 8"
		fi
	else
		fail "$part: uart_rx.gyr --debug did not build or run:"; cat "$tmp/hook.txt" 2>/dev/null
	fi

	if sh "$dir/hooks.sh" "$gyr" "$root" "$part" >"$tmp/hooks.txt" 2>&1; then
		echo "$part: cache hooks: $(grep '^result' "$tmp/hooks.txt" | tr -s ' ')"
	else
		fail "$part: hooks.sh:"; cat "$tmp/hooks.txt"
	fi
done
exit $status
