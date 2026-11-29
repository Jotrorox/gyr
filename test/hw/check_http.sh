#!/bin/sh
# Checks a log of the Phase 3 web-server gate (docs/wifi.md §9): the
# board's test/hw/esp32c3/http.log, which test/hw/esp32c3/http_host writes
# against a C3 running test/hw/esp32c3/web/web.gyr, or test/net/netclient.c
# -H against the same server on the simulator's network device
# (test/http/gate/net.gyr). '#' lines, then one record a line, "TIME LEVEL
# TEXT":
#
#   conn K opened
#   conn K req R GET / 200 BYTES ok
#   conn K req R GET /temp 200 BYTES ok seq N c100 C
#   conn K closed by the server after MS ms idle
#   conn K req R FAIL …   /   conn K FAIL no connection
#
#   test/hw/check_http.sh [-n CONNS] [-m SECONDS] [-w LO..HI] [-b BYTES] LOG
#
#   -n CONNS    the connections (default 64)
#   -m SECONDS  how long the responses must cover, from the first to the
#               last (default 590: a ten-minute run less its last pace and
#               the silence)
#   -w LO..HI   the window of the server's timeout as a client sees it, in
#               ms from its last response to the close (default
#               9500..11500: ten seconds, less what the client waited for
#               the other connections of its round, plus a round trip)
#   -b BYTES    the page's bytes, every / response's body (default: the
#               bytes of test/hw/esp32c3/web/index.html)
#
# It requires: no FAIL line; every connection opened once and only once
# (keep-alive: one TCP connection for all its requests); each connection's
# requests numbered 1, 2, 3 … with no gap, both paths among them, / with
# the page's bytes, /temp with a reading between -40 and 125 degrees C and
# its sequence numbers never going back; the span; and each connection
# closed by the server within the window, once. It prints what it found
# and exits 0 when every check holds, 1 when one fails, 2 on bad usage.

conns=64
min=590
win=9500..11500
here=$(cd "$(dirname "$0")" && pwd)
bytes=
usage="usage: check_http.sh [-n CONNS] [-m SECONDS] [-w LO..HI] [-b BYTES] LOG"
while getopts n:m:w:b: opt; do
	case $opt in
	n) conns=$OPTARG ;;
	m) min=$OPTARG ;;
	w) win=$OPTARG ;;
	b) bytes=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
[ $# -eq 1 ] || { echo "$usage" >&2; exit 2; }
log=$1
[ -r "$log" ] || { echo "check_http.sh: cannot read $log" >&2; exit 2; }
[ -n "$bytes" ] || bytes=$(wc -c <"$here/esp32c3/web/index.html" | tr -d ' ')
lo=${win%..*}
hi=${win#*..}

awk -v conns="$conns" -v min="$min" -v lo="$lo" -v hi="$hi" -v page="$bytes" '
function bad(s) { if (nbad < 10) print "FAIL  " s; nbad++ }
/^#/ || NF == 0 { next }
{
	t = $1 + 0
	if ($3 != "conn") { other++; next }
	k = $4
	if (k !~ /^[0-9]+$/ || k + 0 >= conns) { bad("line " NR ": connection " k " of " conns); next }
	k += 0
	if ($5 == "opened") { opened[k]++; next }
	if ($5 == "FAIL") { bad("line " NR ": " substr($0, index($0, $3))); next }
	if ($5 == "closed") {
		closed[k]++
		ms = $(NF - 2) + 0
		if (ms < lo || ms > hi) bad("line " NR ": conn " k " closed after " ms " ms, not in " lo ".." hi)
		if (ms < mins || !nclose) mins = ms
		if (ms > maxs) maxs = ms
		nclose++
		next
	}
	if ($5 != "req") { bad("line " NR ": " substr($0, index($0, $3))); next }
	r = $6 + 0
	if ($7 == "FAIL") { bad("line " NR ": " substr($0, index($0, $3))); next }
	if (r != last[k] + 1) bad("line " NR ": conn " k " request " r " after " last[k])
	last[k] = r
	if (!opened[k]) bad("line " NR ": conn " k " answered before it was opened")
	if ($7 != "GET" || $9 != "200" || $11 != "ok") { bad("line " NR ": " substr($0, index($0, $3))); next }
	if (!first_set) { first = t; first_set = 1 }
	lastt = t
	n++
	if ($8 == "/") {
		root[k]++
		nroot++
		if ($10 + 0 != page) bad("line " NR ": conn " k " page of " $10 " bytes, not " page)
	} else if ($8 == "/temp") {
		temp[k]++
		ntemp++
		seq = $13 + 0
		c = $15 + 0
		if ($12 != "seq" || $14 != "c100") bad("line " NR ": conn " k " /temp record without its reading")
		if (c < -4000 || c > 12500) bad("line " NR ": conn " k " reading " c / 100 " C")
		if (seen[k] && seq < lastseq[k]) bad("line " NR ": conn " k " sequence " seq " after " lastseq[k])
		lastseq[k] = seq
		seen[k] = 1
	} else bad("line " NR ": path " $8)
}
END {
	for (k = 0; k < conns; k++) {
		if (opened[k] != 1) bad("conn " k " opened " opened[k] + 0 " times, not once")
		if (!root[k] || !temp[k]) bad("conn " k ": " root[k] + 0 " of / and " temp[k] + 0 " of /temp")
		if (closed[k] != 1) bad("conn " k " closed by the server " closed[k] + 0 " times, not once")
	}
	span = lastt - first
	if (span < min) bad("the responses cover " span " s, not " min)
	printf "%d responses (%d of /, %d of /temp) on %d connections over %.1f s; %d closed by the server after %d..%d ms idle\n", n, nroot, ntemp, conns, span, nclose, mins, maxs
	if (nbad) { print nbad " checks failed"; exit 1 }
	print "ok    every response checked, keep-alive, the timeout"
}' "$log"
