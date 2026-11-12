# test/rp2350/run.sh: the WS2812 frames on GPIO16 of a VCD (docs/cores.md §10): every high
# within 8 ns of 375 (a 0) or 875 (a 1), every bit period inside a frame
# within 8 ns of 1250, frames apart by more than 50 us low; frame k must
# be doc.pdf's rainbow at hue 3k (GRB, 16 pixels).
function abs(x) { return x < 0 ? -x : x }
function wheel(h,   k) {
	if (h < 85) { R = 255 - h * 3; G = h * 3; B = 0 }
	else if (h < 170) { k = h - 85; R = 0; G = 255 - k * 3; B = k * 3 }
	else { k = h - 170; R = k * 3; G = 0; B = 255 - k * 3 }
	return G * 65536 + R * 256 + B
}
BEGIN { ns = 1 }
$1 == "$timescale" { ns = $3 == "fs" ? $2 / 1000000 : $3 == "ps" ? $2 / 1000 : $2 }
$1 == "$var" && $5 == "GPIO16" { id = $4 }
/^#/ { now = int((substr($0, 2) + 0) * ns + 0.5); next }
id != "" && length($0) == 1 + length(id) && substr($0, 2) == id {
	v = substr($0, 1, 1) == "1"
	if (v == lv) next
	lv = v
	if (v) {
		if (lastrise && now - lastfall > 50000) end_frame()
		else if (lastrise && abs(now - lastrise - 1250) > 8) { printf "%s: a bit period of %d ns, want 1250 +- 8\n", name, now - lastrise; bad = 1 }
		lastrise = now
	} else {
		h = now - lastrise
		if (abs(h - 375) > 8 && abs(h - 875) > 8) { printf "%s: a high of %d ns, want 375 or 875 +- 8\n", name, h; bad = 1 }
		bit = h > 625
		word = word * 2 + bit
		if (++nb % 24 == 0) { got[nw++] = word; word = 0 }
		lastfall = now
	}
}
function end_frame(   i, want) {
	if (nb != 384) { printf "%s: frame %d has %d bits, want 384\n", name, nf, nb; bad = 1 }
	for (i = 0; i < 16 && i < nw; i++) {
		want = wheel((3 * nf + i * 16) % 256)
		if (got[i] != want) { printf "%s: frame %d pixel %d is %06x, want %06x\n", name, nf, i, got[i], want; bad = 1; break }
	}
	nf++; nb = 0; nw = 0; word = 0
}
END {
	if (lastrise) end_frame()
	printf "%s: %d frames of 16 pixels on GPIO16, each the rainbow at hue 3k; highs 375/875 ns, bits 1250 ns\n", name, nf
	exit bad || nf < 2
}
