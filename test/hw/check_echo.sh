#!/bin/sh
# Checks a log of the UART echo check (test/hw/echo, docs/hw.md §13):
# the board's, as test/hw/echo_host run writes it, or the simulator's, as
# echo_host vcd makes it from mote sim's VCD; the same checks for both.
# '#' lines, then one record per line, "TIME KIND ...", TIME in seconds:
#
#   TIME uart BAUD 8N1         the line's rate (a frame is 10 / BAUD s)
#   TIME part P OFFSET N NAME  part P of the sequence, N bytes from OFFSET
#   TIME send OFFSET HEX...    bytes sent; TIME is the first one's earliest
#                              place on the line, each next a frame later
#   TIME echo OFFSET HEX...    bytes echoed, OFFSET their place in the echo;
#                              TIME is when the host had them
#
#   test/hw/check_echo.sh [-l SECONDS] [-j SECONDS] [-n BYTES] [-m BYTES] LOG
#
#   -l SECONDS  the longest a byte's echo may take after its place on the
#               line (default 0.05: the host's USB-serial latency both ways,
#               generously; the simulator's echo takes under 2 ms)
#   -j SECONDS  how far the echo of a long part may be off the line's own
#               time for it, either way (default 0.005: the host's
#               timestamps jitter by about a USB frame or two at each end)
#   -n BYTES    how many bytes the log must have sent (default 1369, the
#               sequence of echo_host seq)
#   -m BYTES    the shortest part whose pace is measured (default 64)
#
# Checks: every byte sent came back, in order, equal, and nothing else
# (else it says which byte was lost, changed or added, in which part);
# every value 0..255 was among them; each byte's echo came within -l of
# its place on the line, and the first of each part no sooner than 19 bit
# times after it (the echo stores each byte before it sends it: in at its
# stop bit's middle, out ten bits later); the echo of each part of at
# least -m bytes spans the line's time for it within -j (the echo keeps
# the line's pace: the ring does not stall it). It prints what it
# measured and exits 0 when every check holds, 1 when one fails, 2 on bad
# usage.

maxlat=0.05
jitter=0.005
want=1369
minpace=64
usage="usage: check_echo.sh [-l SECONDS] [-j SECONDS] [-n BYTES] [-m BYTES] LOG"
while getopts l:j:n:m: opt; do
	case $opt in
	l) maxlat=$OPTARG ;;
	j) jitter=$OPTARG ;;
	n) want=$OPTARG ;;
	m) minpace=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ $# -ne 1 ]; then
	echo "$usage" >&2
	exit 2
fi
log=$1
if [ ! -r "$log" ]; then
	echo "check_echo: cannot read '$log'" >&2
	exit 2
fi

awk -v maxlat="$maxlat" -v jitter="$jitter" -v want="$want" -v minpace="$minpace" -v name="$log" '
function fail(msg) { print "FAIL  " msg; bad = 1 }
function hex(s,   v) { s = tolower(s); return (index("0123456789abcdef", substr(s, 1, 1)) - 1) * 16 + index("0123456789abcdef", substr(s, 2, 1)) - 1 }
function partof(k,   p) { for (p = nparts; p > 1; p--) if (k >= poff[p]) return p; return 1 }
function where(k,   p) { p = partof(k); return sprintf("byte %d (part %d, %s, its byte %d)", k, p, pname[p], k - poff[p]) }
function ms(s) { return sprintf("%.3f ms", s * 1000) }
NR == 1 && /^#/ { first = substr($0, 3) }
/^#/ { next }
NF < 2 { next }
$2 == "uart" { baud = $3 + 0; frame = 10 / baud; next }
$2 == "part" {
	p = $3 + 0
	poff[p] = $4 + 0; plen[p] = $5 + 0
	s = $0; sub(/^[^ ]+ +[^ ]+ +[^ ]+ +[^ ]+ +[^ ]+ */, "", s); pname[p] = s
	if (p > nparts) nparts = p
	next
}
$2 == "send" || $2 == "echo" {
	if (!baud) { fail("a " $2 " record before the uart record"); exit 1 }
	off = $3 + 0
	for (i = 4; i <= NF; i++) {
		k = off + i - 4
		if ($2 == "send") {
			if (k != nsent && !brokensend) brokensend = sprintf("send record at %s: offset %d, not %d", $1, k, nsent)
			sent[k] = hex($i); ts[k] = $1 + (i - 4) * frame; nsent++
			seen[sent[k]] = 1
		} else {
			if (k != necho && !brokenecho) brokenecho = sprintf("echo record at %s: offset %d, not %d", $1, k, necho)
			echo[k] = hex($i); te[k] = $1 + 0; necho++
		}
	}
	next
}
END {
	printf "log       %s\n", name
	if (first != "") printf "          %s\n", first
	if (!baud) { fail("no uart record: this is no log of echo_host"); exit 1 }
	if (brokensend) fail("the log is broken: " brokensend)
	if (brokenecho) fail("the log is broken: " brokenecho)
	values = 0
	for (v = 0; v < 256; v++) if (v in seen) values++
	printf "bytes     %d sent in %d parts at %d baud, %d echoed\n", nsent, nparts, baud, necho
	if (nsent != want) fail(sprintf("the log sent %d bytes, not the sequence'"'"'s %d", nsent, want))
	if (values != 256) fail(sprintf("%d of the 256 byte values were sent", values))
	# the echo against what was sent: the first difference, said as what it is
	n = necho < nsent ? necho : nsent
	for (k = 0; k < n && echo[k] == sent[k]; k++) ;
	same = k
	if (same < n) {
		if (k + 1 < nsent && echo[k] == sent[k + 1] && (k + 1 >= necho || echo[k + 1] == sent[k + 2]))
			fail(sprintf("%s was lost: 0x%02x was sent, the echo goes on with the next", where(k), sent[k]))
		else if (k + 1 < necho && echo[k + 1] == sent[k] && echo[k] != sent[k])
			fail(sprintf("an extra 0x%02x was echoed before %s", echo[k], where(k)))
		else
			fail(sprintf("%s was changed: 0x%02x sent, 0x%02x echoed", where(k), sent[k], echo[k]))
	} else if (necho < nsent) {
		fail(sprintf("the echo ends after %d of %d bytes: from %s on nothing came back", necho, nsent, where(necho)))
	} else if (necho > nsent) {
		fail(sprintf("%d bytes more were echoed than sent, the first 0x%02x at %.6f s", necho - nsent, echo[nsent], te[nsent]))
	}
	if (same == n && necho == nsent && !bad)
		print "          every byte came back, in order and equal; all 256 values among them"
	# latencies and the pace, over the bytes that match
	for (p = 1; p <= nparts; p++) {
		a = poff[p]; b = poff[p] + plen[p] - 1
		if (b >= same) b = same - 1
		if (b < a) { printf "part %-3d  %4d bytes  not echoed whole  %s\n", p, plen[p], pname[p]; continue }
		lo = ""; hi = ""
		for (k = a; k <= b; k++) {
			l = te[k] - ts[k]
			if (lo == "" || l < lo) lo = l
			if (hi == "" || l > hi) { hi = l; hik = k }
		}
		line = sprintf("part %-3d  %4d bytes  latency %s .. %s", p, plen[p], ms(lo), ms(hi))
		if (hi > alllat || p == 1) { if (hi > alllat) alllat = hi }
		if (lo < allmin || p == 1) allmin = lo
		if (hi > maxlat + 0)
			fail(sprintf("%s came back %s after its place on the line, more than %s", where(hik), ms(hi), ms(maxlat)))
		floor = 1.9 * frame
		if (te[a] - ts[a] < floor)
			fail(sprintf("%s came back %s after its place on the line, sooner than an echo can (19 bit times, %s): a wire from TX to RX?", where(a), ms(te[a] - ts[a]), ms(floor)))
		if (plen[p] >= minpace + 0 && b == poff[p] + plen[p] - 1) {
			span = te[b] - te[a]; line_t = (plen[p] - 1) * frame; d = span - line_t
			line = line sprintf("; pace %s, the line'"'"'s %s (%+.3f ms)", ms(span), ms(line_t), d * 1000)
			paced++
			if (d > jitter + 0 || -d > jitter + 0)
				fail(sprintf("part %d (%d bytes) was echoed over %s, the line takes %s for it: %+.3f ms, more than %s off", p, plen[p], ms(span), ms(line_t), d * 1000, ms(jitter)))
		}
		printf "%s  %s\n", line, pname[p]
	}
	if (allmin != "")
		printf "latency   %s .. %s, at most %s; %d part%s paced within %s\n", ms(allmin), ms(alllat), ms(maxlat), paced, (paced == 1 ? "" : "s"), ms(jitter)
	if (bad)
		exit 1
	print "ok        the echo is the sequence, byte for byte, within the latency and at the line'"'"'s pace"
}
' "$log"
