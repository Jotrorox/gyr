#!/bin/sh
# std.http's request reader against the corpus (docs/http.md §8.2).
#
# corpus/*.http are 40 raw requests, as a client sent them (CR LF line
# ends; 18 of them malformed). corpus.gyr reads each into flash at compile
# time and feeds it to http.read_request through a std.test.pipe, inside
# the simulator: once whole, once a byte a read, once seven bytes a read.
# It prints what was parsed (or the status the request is refused with)
# on UART0, and whether the three readings agree; this script takes that
# text from the simulator's `uart` line and compares it with corpus.txt,
# which is written by hand from RFC 9112, not from the reader's output.
#
# Every file of corpus/ must be named in corpus.gyr, and there are 40.
#
# usage: test/http/run.sh GYR ROOT [PART]       (PART: rp2040, the default, or rp2350)

set -u
gyr=$1
root=$(cd "$2" && pwd)
part=${3:-rp2040}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/http
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-http.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0

n=0
for f in "$dir"/corpus/*.http; do
	n=$((n + 1))
	name=$(basename "$f" .http)
	grep -q "io.read_bytes(\"corpus/$name.http\")" "$dir/corpus.gyr" || {
		echo "FAIL corpus/$name.http is not read by corpus.gyr"
		fail=1
	}
	grep -q "^== $name\$" "$dir/corpus.txt" || {
		echo "FAIL corpus/$name.http has no block in corpus.txt"
		fail=1
	}
done
[ "$n" -eq 40 ] || { echo "FAIL the corpus has $n requests, not 40"; fail=1; }

printf 'until 4s\nuart GPIO0 115200\nexpect stop break\n' >"$tmp/run.sim"
(cd "$dir" && "$gyr" sim corpus.gyr --target "$part" "$tmp/run.sim") >"$tmp/sim.out" 2>"$tmp/sim.err"
code=$?
if [ $code -ne 0 ]; then
	echo "FAIL gyr sim corpus.gyr exits $code"
	sed 's/^/      /' "$tmp/sim.err" | head -n 20
	exit 1
fi
# the uart line: uart GPIO0 "TEXT" (N bytes at B baud); TEXT's only
# escapes are \n (the harness prints every other such byte as %XX)
sed -n 's/^uart GPIO0 *"\(.*\)" ([0-9]* bytes at [0-9]* baud.*$/\1/p' "$tmp/sim.out" |
	awk '{ gsub(/\\n/, "\n"); printf "%s", $0 }' >"$tmp/corpus.txt"
if ! cmp -s "$tmp/corpus.txt" "$dir/corpus.txt"; then
	echo "FAIL the reader's output differs from corpus.txt"
	diff -u "$dir/corpus.txt" "$tmp/corpus.txt" | head -n 60 | sed 's/^/      /'
	fail=1
fi
# The whole keep-alive server of keepalive/ (docs/http.md §7): the executor,
# the pipe, read_request, respond, respond_fmt and refuse, under a ceiling.
LIMIT=16384
flash=$( (cd "$dir/keepalive" && "$gyr" size --target "$part" keepalive.gyr) 2>/dev/null |
	sed -n '1s/^flash \([0-9]*\) of.*/\1/p')
echo "the keep-alive server on the $part: ${flash:-?} bytes of flash (at most $LIMIT)"
[ -n "$flash" ] && [ "$flash" -le "$LIMIT" ] || fail=1

blocks=$(grep -c '^== ' "$tmp/corpus.txt")
same=$(grep -c '^the same 1 and 7 bytes a read$' "$tmp/corpus.txt")
echo "http corpus on the $part: $blocks requests read, $same the same in three chunkings"
[ "$blocks" -eq 40 ] && [ "$same" -eq 40 ] || fail=1
exit $fail
