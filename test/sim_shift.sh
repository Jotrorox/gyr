#!/bin/sh
# A simulator script's times moved later by US microseconds, for a part
# that starts main that much later than the script was written for: the
# RP2350, whose crystal's 64 ms start-up (docs/hw.md §15.4) starts main
# 63168 us later than the 1 ms the shared scripts assume (63 × 47 × 256
# cycles of its 12 MHz crystal). Moved: `until T`, `at T:`, a trailing
# `at T` of an expect line, and `after T1 before T2`; times in ns, us, ms
# or s. A time of 0 (a pin's level from the start) stays; comments,
# durations inside other statements and everything else are kept (the
# fields of a moved line are joined by single spaces).
#
# usage: sh test/sim_shift.sh US <IN.sim >OUT.sim
set -u
awk -v d="$1" '
function us(t,   n, u) {
	n = t + 0; u = t; sub(/^[0-9.]+/, "", u)
	if (u == "ns") return n / 1000
	if (u == "us") return n
	if (u == "ms") return n * 1000
	if (u == "s") return n * 1000000
	return -1
}
function moved(t,   v) { v = us(t); return v <= 0 ? t : sprintf("%dns", (v + d) * 1000 + 0.5) }
/^#/ || NF == 0 { print; next }
$1 == "until" { $2 = moved($2); print; next }
$1 == "at" && $2 ~ /:$/ { t = $2; sub(/:$/, "", t); $2 = moved(t) ":"; print; next }
$1 == "expect" {
	for (i = 3; i < NF; i++) {
		if ($i == "after" && $(i + 2) == "before") { $(i + 1) = moved($(i + 1)); $(i + 3) = moved($(i + 3)) }
	}
	if ($(NF - 1) == "at") $NF = moved($NF)
	print; next
}
{ print }'
