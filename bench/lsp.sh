#!/bin/sh
# The speed of `gyr lsp` (docs/lsp.md §8): the plan's "100 edits per
# second of a 2 000-line file without exceeding 50 ms per check". A
# session opens a generated program of exactly 2 000 lines and sends 100
# textDocument/didChange edits of it back to back, each the whole text
# with one literal changed (full sync, as the server asks), then shutdown
# and exit. The server checks after every edit and, with --profile, says
# on stderr how long each check took and its peak RSS. Five sessions are
# run; the table gives the median check, the slowest check of all five,
# the edits per second of the median session (wall clock, `time -p`,
# startup included) and how much the peak RSS grew from the 11th check to
# the last in the median session (a leak would grow it with every check:
# the program a check makes is megabytes, the text of an edit 40 KB; the
# allocator's own noise, macOS's per-CPU magazines, is a few hundred KB).
#
#   bench/lsp.sh            measure; fail (exit 1) when a check is over
#                           LIMIT_MS, the rate under 100 edits per second
#                           or the RSS grew more than RSS_KB
#   UPDATE=1 bench/lsp.sh   also rewrite bench/lsp.txt with the numbers
#
# CI runs it (the job lsp-speed). env: GYR  the gyr binary (default:
# built into build-bench/ by meson); LIMIT_MS (default 50); RSS_KB
# (default 2048); EDITS (default 100).

set -u
export LC_ALL=C
root=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$root" || exit 2
limit=${LIMIT_MS:-50}
rss_limit=${RSS_KB:-2048}
table=bench/lsp.txt
edits=${EDITS:-100}
lines=2000

if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	meson_build "$root/build-bench" || { echo "lsp.sh: build failed" >&2; exit 2; }
	GYR=$root/build-bench/gyr
fi
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/lsp.XXXXXX")" && pwd -P) || exit 2
trap 'rm -rf "$tmp"' EXIT

# The program: functions of eleven lines that each call the one before,
# padded with comments to exactly $lines lines. Edit k changes the
# literal 1 of function k.
awk -v lines=$lines '
BEGIN {
	print "// bench/lsp.sh: a generated program of " lines " lines"
	print "static var ACC: u16 = 0"
	print ""
	n = 3
	nf = 0
	while (n + 11 + 6 <= lines) {
		nf++
		print "fn f" nf "(a: u8, b: u8) -> u16 {"
		print "    var t: u16 = a as u16"
		print "    let buf: [u8; 4] = [a, b, 1, 2]"
		print "    for x in buf {"
		print "        t = t +% x as u16"
		print "    }"
		print "    if a > b {"
		print "        t = t +% " (nf > 1 ? "f" (nf - 1) "(b, a)" : "7")
		print "    }"
		print "    t"
		print "}"
		n += 11
	}
	print ""
	print "fn main() -> never {"
	print "    loop {"
	print "        ACC = f" nf "(1, 2)"
	print "    }"
	print "}"
	n += 6
	while (n < lines) {
		print "// padding"
		n++
	}
}' >"$tmp/main.gyr"
got=$(wc -l <"$tmp/main.gyr" | tr -d ' ')
[ "$got" -eq "$lines" ] || { echo "lsp.sh: the program has $got lines, not $lines" >&2; exit 2; }
if ! (cd "$tmp" && "$GYR" check --std "$root/std" main.gyr >"$tmp/out" 2>&1); then
	echo "lsp.sh: the generated program does not check:" >&2
	cat "$tmp/out" >&2
	exit 2
fi

# The session, framed. The program has no quote, backslash or tab, so
# its JSON text is its lines joined by \n.
awk -v uri="file://$tmp/main.gyr" -v edits=$edits '
function frame(m) { printf "Content-Length: %d\r\n\r\n%s", length(m), m }
{ l[NR] = $0 }
END {
	frame("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"capabilities\":{}}}")
	for (e = 0; e <= edits; e++) {
		t = ""
		for (i = 1; i <= NR; i++) {
			s = l[i]
			# edit e: the e-th "[a, b, 1, 2]" becomes "[a, b, <e % 200>, 2]"
			if (e > 0 && index(s, "[a, b, 1, 2]") && ++seen == e)
				sub(/\[a, b, 1, 2\]/, "[a, b, " (e % 200) ", 2]", s)
			t = t s "\\n"
		}
		seen = 0
		if (e == 0)
			frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"" uri "\",\"languageId\":\"gyr\",\"version\":1,\"text\":\"" t "\"}}}")
		else
			frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"" uri "\",\"version\":" (e + 1) "},\"contentChanges\":[{\"text\":\"" t "\"}]}}")
	}
	frame("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}")
	frame("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}")
}' "$tmp/main.gyr" >"$tmp/session"

: >"$tmp/checks"
: >"$tmp/rates"
: >"$tmp/growth"
for run in 1 2 3 4 5; do
	( cd "$tmp" && time -p "$GYR" lsp --profile --std "$root/std" <"$tmp/session" \
		>"$tmp/out" 2>"$tmp/err.$run" ) 2>"$tmp/time"
	n=$(grep -c '^lsp: check ' "$tmp/err.$run")
	if [ "$n" -ne $((edits + 1)) ] || grep -q '"severity"' "$tmp/out"; then
		echo "lsp.sh: session $run made $n checks, not $((edits + 1)), or reported errors:" >&2
		grep -v '^lsp: check ' "$tmp/err.$run" >&2
		exit 2
	fi
	# the checks after the 100 edits (not the one after didOpen)
	awk '/^lsp: check / && $3 > 1 { print $6 }' "$tmp/err.$run" >>"$tmp/checks"
	awk '/^lsp: check / && $3 == 11 { a = $10 } /^lsp: check / { b = $10 } END { print b - a }' \
		"$tmp/err.$run" >>"$tmp/growth"
	awk -v e=$edits '$1 == "real" { printf "%d\n", e / ($2 > 0 ? $2 : 0.01) }' "$tmp/time" >>"$tmp/rates"
done
median=$(sort -n "$tmp/checks" | awk '{ v[NR] = $1 } END { printf "%.1f", v[int((NR + 1) / 2)] }')
slowest=$(sort -n "$tmp/checks" | tail -n 1 | awk '{ printf "%.1f", $1 }')
rate=$(sort -n "$tmp/rates" | sed -n 3p)
growth=$(sort -n "$tmp/growth" | sed -n 3p)

fail=0
{
	printf '%-44s %8s\n' "checks per session (didOpen + edits)" "$((edits + 1))"
	printf '%-44s %5s ms\n' "median check of a $lines-line file" "$median"
	printf '%-44s %5s ms\n' "slowest check of 5 sessions" "$slowest"
	printf '%-44s %8s\n' "edits per second, back to back" "$rate"
	printf '%-44s %5s KB\n' "peak RSS growth, check 11 to $((edits + 1))" "$growth"
} >"$tmp/table"
cat "$tmp/table"
if awk -v s="$slowest" -v l="$limit" 'BEGIN { exit !(s > l) }'; then
	echo "lsp.sh: a check took $slowest ms, more than $limit ms" >&2
	fail=1
fi
if [ "$rate" -lt 100 ]; then
	echo "lsp.sh: $rate edits per second, fewer than 100" >&2
	fail=1
fi
if [ "$growth" -gt "$rss_limit" ]; then
	echo "lsp.sh: the peak RSS grew $growth KB over the session, more than $rss_limit KB" >&2
	fail=1
fi
if [ "${UPDATE:-0}" = 1 ]; then
	{
		echo "# gyr lsp, $edits edits of a $lines-line file (bench/lsp.sh); limits: $limit ms per check,"
		echo "# 100 edits per second, $rss_limit KB of peak RSS growth"
		cat "$tmp/table"
	} >"$table"
	echo "lsp.sh: wrote $table"
fi
[ "$fail" -eq 0 ] && echo "lsp.sh: every check within $limit ms, at least 100 edits per second"
exit $fail
