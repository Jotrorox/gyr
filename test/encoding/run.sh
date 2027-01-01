#!/bin/sh
# std.encoding natively: run the format and number tests through gyr
# test --host (in the simulator they run with gyr test std), and
# test/encoding/tests: 10 000 decimals against this machine's strtod, as_f64
# and the writers' float of both formats, on each AArch64 host that runs here
# (macos-aarch64 on an Apple silicon Mac, linux-aarch64 natively or in
# GYR_CONTAINER; each skipped with a line otherwise). Then the pinned deflate
# streams of test/encoding/flate through zlib (skipped without python3), and
# the table made again by floats.c with this libc, which must give the same
# bytes (skipped without a C compiler, and on Windows).
#
#   sh test/encoding/run.sh GYR ROOT

set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"
CC=${CC:-cc}
fail=0
pass=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1"; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-encoding.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) native=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) native=linux-aarch64 ;;
*) native= ;;
esac

# each directory and the least number of tests it has
for host in macos-aarch64 linux-aarch64; do
	if [ "$host" != "$native" ] && { [ "$host" = macos-aarch64 ] || [ -z "${GYR_CONTAINER:-}" ]; }; then
		echo "skip  $host: not this machine${GYR_CONTAINER:+, and no container runs macOS} (GYR_CONTAINER runs linux-aarch64)"
		continue
	fi
	for d in std/encoding/num:9 std/encoding/json:24 std/encoding/toml:16 std/encoding/xml:41 std/encoding/yaml:16 std/encoding/ini:3 std/encoding/flate:22 std/encoding/hex:3 std/encoding/base64:4 std/encoding/csv:5 std/encoding/cbor:6 std/encoding/url:8 std/time:5 test/encoding:8; do
		dir=${d%:*}
		least=${d#*:}
		if (cd "$root" && "$gyr" test --host "$host" "$dir") >"$tmp/out" 2>&1 &&
			n=$(sed -n 's/^result    \([0-9]*\) passed, 0 failed$/\1/p' "$tmp/out") && [ "${n:-0}" -ge "$least" ]; then
			ok "$host: $dir's $n tests"
		else
			cat "$tmp/out"
			bad "$host: $dir's tests (at least $least, all passing)"
		fi
	done
	if (cd "$root" && bounded 120 "$gyr" run --host "$host" --until 20s test/encoding/xml_fetch/main.gyr) >"$tmp/out" 2>&1 &&
		grep -qx 'validated' "$tmp/out"; then
		ok "$host: XML fetch and validation over loopback"
	else
		cat "$tmp/out"
		bad "$host: XML fetch and validation over loopback"
	fi
done

# encoding.flate's own streams, pinned by test/encoding/flate/zlib.gyr,
# inflate to their inputs with zlib itself (skipped without python3)
if python3 -c 'import zlib' >/dev/null 2>&1; then
	if python3 - "$root/test/encoding/flate" <<'PY'; then
import gzip, os, sys, zlib
d = sys.argv[1]
def rd(n):
    with open(os.path.join(d, n), 'rb') as f:
        return f.read()
text, mixed = rd('corpus.txt'), rd('mixed.bin')
for name, src in (('corpus.o1', text), ('corpus.o6', text), ('corpus.o9', text), ('mixed.o0', mixed), ('mixed.o6', mixed)):
    assert zlib.decompress(rd(name)) == src, name
assert gzip.decompress(rd('corpus.og')) == text, 'corpus.og'
PY
		ok "test/encoding/flate's deflate streams inflate with zlib"
	else
		bad "test/encoding/flate's deflate streams with zlib"
	fi
else
	echo "skip  no python3 with zlib: test/encoding/flate's streams not checked against zlib"
fi

case $(uname -s) in
MINGW* | MSYS* | CYGWIN*) win=1 ;;
*) win= ;;
esac
if [ -n "$win" ]; then
	# (MinGW's printf and strtod are the Microsoft C library's, which do not
	# round every decimal correctly)
	echo "skip  Windows: its C library's printf is not the table's reference"
elif $CC -std=c11 -O2 -o "$tmp/floats" "$root/test/encoding/floats.c" -lm 2>"$tmp/cc"; then
	"$tmp/floats" >"$tmp/floats.txt"
	if cmp -s "$tmp/floats.txt" "$root/test/encoding/tests/floats.txt"; then
		ok "floats.c with this libc makes test/encoding/tests/floats.txt again"
	else
		bad "floats.c with this libc makes another floats.txt than the committed one"
	fi
else
	echo "skip  no C compiler ($CC): the table not made again"
fi

echo "encoding: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
