# The WS2812 timing of one signal of a VCD, summarised (docs/drivers.md
# §9.6, docs/hw.md §14.2): the gate's evidence that the simulator's pin
# matches the WS2812B datasheet, independent of the simulator's own
# decoder (docs/sim.md §9.10). A low of 50 us or more ends a frame; a
# low inside a frame past its data window and short of that is a gap,
# counted but no fault (the chip waits; docs/drivers.md §9.2).
#
#   awk -v sig=GPIO16 [-v rainbow=1] -f vcd.awk RUN.vcd
#
# Prints each high time (rounded to the ns) with its count, the bit
# periods and the lows inside a frame, the shortest latch between frames,
# whether every time is inside the datasheet's windows, and with rainbow=1
# whether frame k is the example's rainbow at hue 3k (GRB, 16 pixels).
# Exits 1 when a time is outside its window, a frame is not of whole
# pixels or not the rainbow, or there are fewer than two frames.
function abs(x) { return x < 0 ? -x : x }
function wheel(h,   k) {
	if (h < 85) { R = 255 - h * 3; G = h * 3; B = 0 }
	else if (h < 170) { k = h - 85; R = 0; G = 255 - k * 3; B = k * 3 }
	else { k = h - 170; R = k * 3; G = 0; B = 255 - k * 3 }
	return G * 65536 + R * 256 + B
}
function why(msg) { if (!bad++) first = msg }
BEGIN { ns = 1 }
$1 == "$timescale" { n = $2 + 0; u = $3; if (u == "$end") { u = $2; sub(/[0-9]+/, "", u) }
	ns = n * (u == "fs" ? 0.000001 : u == "ps" ? 0.001 : u == "us" ? 1000 : 1) }
$1 == "$var" && $5 == sig { id = $4 }
/^#/ { now = substr($0, 2) * ns; next }
id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
	v = substr($0, 1, 1) == "1"
	if (v == lv) next
	lv = v
	if (v) {
		if (seen && nb) {
			lo = now - lastfall
			if (lo >= 50000) {
				end_frame()
				if (!latch || lo < latch) latch = lo
			} else {
				l = int(lo + 0.5)
				if (l > (lastbit ? 600 : 1000)) {
					# past the data window, short of the latch: the chip
					# waits (a cpu engine's burst a pixel)
					gaps++
					if (l > gapmax) gapmax = l
				} else {
					if (l < (lastbit ? 300 : 700))
						why(sprintf("a low of %d ns after a %d", l, lastbit))
					if (!nlo || l < lomin) lomin = l
					if (l > lomax) lomax = l
					nlo++
					p = int(now - lastrise + 0.5)
					if (!nper || p < pmin) pmin = p
					if (p > pmax) pmax = p
					nper++
				}
			}
		}
		seen = 1
		lastrise = now
	} else if (seen) {
		h = int(now - lastrise + 0.5)
		bit = h > 600
		if (bit ? (h < 650 || h > 950) : (h < 250 || h > 550))
			why(sprintf("a high of %d ns", h))
		highs[bit, h]++
		if (!(h in hseen)) { hseen[h] = 1; hl[nh++] = h }
		word = word * 2 + bit
		if (++nb % 24 == 0) { got[nw++] = word; word = 0 }
		lastbit = bit
		lastfall = now
	}
}
function end_frame(   i, want) {
	if (nb % 24) why(sprintf("frame %d has %d bits", nf, nb))
	if (!nf) px = nb / 24
	else if (nb / 24 != px) px = -1
	for (i = 0; rainbow && i < 16 && i < nw; i++) {
		want = wheel((3 * nf + i * 16) % 256)
		if (got[i] != want) { why(sprintf("frame %d pixel %d is %06x, not the rainbow's %06x", nf, i, got[i], want)); break }
	}
	if (rainbow && nb != 384) why(sprintf("frame %d has %d bits, not 384", nf, nb))
	nf++; nb = 0; nw = 0; word = 0
}
END {
	if (seen && nb && now - lastfall >= 50000) end_frame()
	if (nf < 2) why(sprintf("%d frames", nf))
	pxs = px < 0 ? "differing" : px ""
	rb = rainbow ? ", each the rainbow at hue 3k (GRB)" : ""
	printf "frames    %d of %s pixels%s\n", nf, pxs, rb
	for (b = 0; b < 2; b++) {
		line = ""
		# the high times of each bit value in increasing order
		for (i = 0; i < nh; i++) for (j = i + 1; j < nh; j++) if (hl[j] < hl[i]) { t = hl[i]; hl[i] = hl[j]; hl[j] = t }
		for (i = 0; i < nh; i++) if ((b, hl[i]) in highs) line = line sprintf(" %d ns x%d", hl[i], highs[b, hl[i]])
		if (line == "") line = " none"
		printf "highs %d  %s\n", b, line
	}
	printf "bits      %d..%d ns rise to rise within a frame\n", pmin, pmax
	printf "lows      %d..%d ns within a frame\n", lomin, lomax
	if (gaps) printf "gaps      %d lows past the data window inside a frame, the longest %.1f us\n", gaps, gapmax / 1000
	if (latch) printf "latch     %.1f us between frames at least\n", latch / 1000
	if (bad) printf "datasheet %d outside the WS2812B's windows, the first %s\n", bad, first
	else printf "datasheet every high and low within the WS2812B's windows: T0H 250..550, T1H 650..950, T0L 700..1000, T1L 300..600 ns, a latch of 50 us or more\n"
	exit (bad > 0)
}
