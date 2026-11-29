# test/gpu/compare.awk: an engine's lines (the file given second) against
# the expected ones (the first), as test/gpu/lanes and test/gpu/draw print
# them (docs/gpu.md §10.9). A line is KIND NAME VALUES…:
#   exact NAME …      every value the same
#   ulp N NAME …      floats as their bits in decimal: within N ulps (a
#                     zero of either sign is 0 ulps from the other)
#   abs E NAME …      integers (a value times 10^9): within E
#   ftz NAME …        floats as bits: the same, or the expected one is a
#                     subnormal and this one the zero of its sign (a GPU
#                     that flushes subnormals, docs/gpu.md §10.9)
#   device NAME …     the engine's own: not compared
# "nan" matches "nan". Prints a line per value that differs (at most 20)
# and exits 1 when one does, or when a line is missing or extra.
#
#     awk -f compare.awk EXPECTED ACTUAL
function ord(b) {   # a float's bits as an ordered integer
	b = b + 0
	if (b >= 2147483648) return -(b - 2147483648)
	return b
}
function sub_(b) { b = b + 0; if (b >= 2147483648) b -= 2147483648; return b > 0 && b < 8388608 }
function sign(b) { return (b + 0) >= 2147483648 }
function same(kind, arg, e, a,   d) {
	# as strings: an awk may read "nan" as a number (macOS's does), and a
	# NaN compares equal to anything there
	if ((e "") == (a "")) return 1
	if ((e "") == "nan" || (a "") == "nan") return 0
	if (kind == "ulp") { d = ord(e) - ord(a); if (d < 0) d = -d; return d <= arg }
	if (kind == "abs") { d = (e + 0) - (a + 0); if (d < 0) d = -d; return d <= arg }
	if (kind == "ftz") return sub_(e) && (a + 0) == (sign(e) ? 2147483648 : 0)
	return 0
}
function parse(line, rec,   n, f, k, arg, name, first) {
	n = split(line, f, " ")
	k = f[1]
	arg = 0
	first = 3
	if (k == "ulp" || k == "abs") { arg = f[2] + 0; name = f[3]; first = 4 } else name = f[2]
	rec["kind"] = k; rec["arg"] = arg; rec["name"] = name
	rec["n"] = 0
	for (i = first; i <= n; i++) rec[++rec["n"]] = f[i]
	return name
}
FNR == NR { want[FNR] = $0; nw = FNR; next }
{ got[FNR] = $0; ng = FNR }
END {
	bad = 0; shown = 0
	if (nw != ng) { print "lines: " ng ", expected " nw; bad = 1 }
	for (l = 1; l <= nw && l <= ng; l++) {
		delete E; delete A
		parse(want[l], E); parse(got[l], A)
		if (E["name"] != A["name"] || E["kind"] != A["kind"]) {
			print "line " l ": " A["kind"] " " A["name"] ", expected " E["kind"] " " E["name"]
			bad = 1; continue
		}
		if (E["kind"] == "device") continue
		if (E["n"] != A["n"]) { print E["name"] ": " A["n"] " values, expected " E["n"]; bad = 1; continue }
		for (i = 1; i <= E["n"]; i++)
			if (!same(E["kind"], E["arg"], E[i], A[i])) {
				bad = 1
				if (shown++ < 20) print E["name"] "[" i - 1 "]: " A[i] ", expected " E[i] " (" E["kind"] ")"
			}
	}
	if (shown > 20) print "… " shown - 20 " more"
	exit bad
}
