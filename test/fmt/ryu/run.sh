#!/bin/sh
# std.fmt.ryu against the committed tables (docs/fmt.md §11.4): 10 000
# random doubles and 10 000 random floats with their shortest round-trip
# decimals, under mote test natively on each AArch64 host that runs here
# (macos-aarch64 on an Apple silicon Mac, linux-aarch64 natively or in
# MOTE_CONTAINER; each skipped with a line otherwise), and print.mt's
# output (fmt.sink.print to stdout, fmt.write) against print.out. Then the tables
# made again by table.c with this machine's libc, which must give the same
# bytes (skipped without a C compiler).
#
#   sh test/fmt/ryu/run.sh MOTE ROOT

set -u
mote=$1
root=$2
CC=${CC:-cc}
fail=0
pass=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1"; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-ryu.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) native=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) native=linux-aarch64 ;;
*) native= ;;
esac

for host in macos-aarch64 linux-aarch64; do
	if [ "$host" != "$native" ] && { [ "$host" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "skip  $host: not this machine${MOTE_CONTAINER:+, and no container runs macOS} (MOTE_CONTAINER runs linux-aarch64)"
		continue
	fi
	if (cd "$root" && "$mote" test --host "$host" test/fmt/ryu) >"$tmp/out" 2>&1 &&
		grep -q '^result    3 passed, 0 failed' "$tmp/out"; then
		ok "$host: 10 000 doubles, 10 000 floats and 2 000 texts as the tables have them"
	else
		cat "$tmp/out"
		bad "$host: std.fmt.ryu against test/fmt/ryu/tests/*.txt"
	fi
	# fmt.sink.print to stdout and fmt.write, every conversion (docs/fmt.md §11.5)
	if (cd "$root" && "$mote" run --host "$host" test/fmt/ryu/print.mt) >"$tmp/print" 2>&1 &&
		cmp -s "$tmp/print" "$root/test/fmt/ryu/print.out"; then
		ok "$host: print.mt's output is print.out"
	else
		diff "$root/test/fmt/ryu/print.out" "$tmp/print"
		bad "$host: print.mt's output against print.out"
	fi
done

if $CC -std=c11 -O2 -o "$tmp/table" "$root/test/fmt/ryu/table.c" -lm 2>"$tmp/cc"; then
	"$tmp/table" 64 10000 1 >"$tmp/f64.txt" && "$tmp/table" 32 10000 2 >"$tmp/f32.txt"
	for t in f64 f32; do
		if cmp -s "$tmp/$t.txt" "$root/test/fmt/ryu/tests/$t.txt"; then
			ok "table.c with this libc makes test/fmt/ryu/tests/$t.txt again"
		else
			bad "table.c with this libc makes another $t.txt than the committed one"
		fi
	done
else
	echo "skip  no C compiler ($CC): the tables not made again"
fi

echo "ryu: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
