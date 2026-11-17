#!/bin/sh
# Checks a frame log of the Phase 2 gate, std/drivers/ws2812/examples/
# two_cores.mt (docs/hw.md §14), in the format of `mote flash --monitor`
# (docs/flash.md §6) and of `mote sim --log`: '#' lines, then one record
# per line, "TIME LEVEL TEXT", a record "frame N" each time core 1 has
# written frame N to the strip. docs/hw.md §14.3 is the spec; it says where
# the window comes from.
#
#   test/hw/check_ws2812.sh [-P PART] [-p LO..HI] [-t PPM] [-m SECONDS] LOG
#
#   -P PART     rp2350 (the Pico 2, the default) or rp2040 (the Pico), for
#               the messages; both have the same window
#   -p LO..HI   the window of the frame period in seconds (default
#               0.016..0.016040: animate's timer.after(16.ms()), plus its
#               loop's work, 12.5 us on the RP2350 and 15 us on the RP2040
#               in the simulator, at most doubled on a board)
#   -t PPM      the window's widening each way, in parts per million
#               (default 200: the crystal's 100, and 100 for the host's
#               timestamps, ±30 ms at each end of a ten-minute log)
#   -m SECONDS  how long the frames must cover (default 600: ten minutes):
#               from the first to the last and one period more, since a
#               log of ten minutes starts up to a period before its first
#               frame
#
# It measures the frame period from the first and the last record and the
# frame numbers they carry, and requires every number from the first to
# the last, each once and in order (a lost record, a restart, a record the
# monitor could not decode), no gap between two records longer than ten
# periods (the strip stalled), and the span. It prints what it measured
# and exits 0 when every check holds, 1 when one fails, 2 on bad usage.

part=rp2350
win=0.016..0.016040
ppm=200
min=600
usage="usage: check_ws2812.sh [-P PART] [-p LO..HI] [-t PPM] [-m SECONDS] LOG"
while getopts P:p:t:m: opt; do
	case $opt in
	P) part=$OPTARG ;;
	p) win=$OPTARG ;;
	t) ppm=$OPTARG ;;
	m) min=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
case $part in
rp2350) board="the Pico 2" ;;
rp2040) board="the Pico" ;;
rp2350-riscv) board="the Pico 2 in RISC-V mode" ;;
*) echo "check_ws2812: no part '$part' (rp2350, rp2350-riscv or rp2040)" >&2; exit 2 ;;
esac
case $win in
*..*) lo=${win%..*} hi=${win#*..} ;;
*) echo "check_ws2812: -p takes LO..HI in seconds, as in 0.016..0.016040" >&2; exit 2 ;;
esac
if [ $# -ne 1 ]; then
	echo "$usage" >&2
	exit 2
fi
log=$1
if [ ! -r "$log" ]; then
	echo "check_ws2812: cannot read '$log'" >&2
	exit 2
fi

awk -v lo="$lo" -v hi="$hi" -v ppm="$ppm" -v min="$min" -v board="$board" -v name="$log" '
function fail(msg) { print "FAIL  " msg; bad = 1 }
/^#/ { next }
NF < 3 { next }
$2 == "?" { undecoded++; next }
{
	text = $0
	sub(/^[^ ]+ +[^ ]+ +/, "", text)
}
text ~ /^frame [0-9]+$/ {
	t = $1 + 0
	n = $NF + 0
	if (frames && n != last_n + 1) {
		if (n <= last_n) {
			if (!restart) restart = t
		} else {
			lost += n - last_n - 1
			if (!first_lost) first_lost = last_n + 1
		}
	}
	if (frames) {
		gap = t - last_t
		if (gap > max_gap) { max_gap = gap; max_gap_at = last_t }
	} else {
		first_t = t; first_n = n
	}
	last_t = t; last_n = n
	frames++
	next
}
{ other++ }
END {
	if (frames < 2) {
		printf "FAIL  %s: %d frame record%s; at least two are needed\n", name, frames, (frames == 1 ? "" : "s")
		exit 1
	}
	span = last_t - first_t
	period = span / (last_n - first_n)
	plo = lo * (1 - ppm / 1e6); phi = hi * (1 + ppm / 1e6)
	printf "log       %s: %d frames, %d to %d, over %.3f s (%s)\n", name, frames, first_n, last_n, span, board
	printf "period    %.6f ms (%.3f frames a second); the window %.6f to %.6f ms\n", period * 1000, 1 / period, plo * 1000, phi * 1000
	printf "gaps      the longest %.3f ms, at %.3f s\n", max_gap * 1000, max_gap_at
	if (restart) fail(sprintf("the frame numbers start again at %.6f s: the board restarted", restart))
	if (lost) fail(sprintf("%d frame number%s missing, the first %d: a record lost", lost, (lost == 1 ? "" : "s"), first_lost))
	if (undecoded) fail(sprintf("%d record%s the monitor could not decode", undecoded, (undecoded == 1 ? "" : "s")))
	if (period < plo || period > phi) fail(sprintf("a frame every %.6f ms, outside %.6f to %.6f ms", period * 1000, plo * 1000, phi * 1000))
	if (max_gap > 10 * hi) fail(sprintf("%.3f ms without a frame at %.3f s, more than ten periods: the strip stalled", max_gap * 1000, max_gap_at))
	if (span + period < min) fail(sprintf("the frames cover %.3f s, less than %s s", span + period, min))
	if (other) printf "note      %d other record%s\n", other, (other == 1 ? "" : "s")
	if (!bad) printf "ok        every frame from %d to %d once and in order, the period in its window, %.3f s covered\n", first_n, last_n, span + period
	exit bad
}' "$log"
