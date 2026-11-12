#!/bin/sh
# The test of tools/svd2mote (docs/manifest.md §16.4): builds it with
# tools/build.sh, converts test/tools/mini.svd and compares the result with
# mini.expected, and checks that bad.svd (overlapping fields) is refused
# with its message. UPDATE=1 rewrites mini.expected.
#
#   test/svd2mote.sh OUT_DIR
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: test/svd2mote.sh OUT_DIR}
OUT=$out sh "$root/tools/build.sh" || exit 1
t=$root/test/tools
"$out/svd2mote" "$t/mini.svd" UART0 UART1 TIMER PPB= >"$out/mini.out" 2>&1 || { cat "$out/mini.out"; exit 1; }
if [ "${UPDATE:-}" = 1 ]; then
	cp "$out/mini.out" "$t/mini.expected"
fi
diff -u "$t/mini.expected" "$out/mini.out" || exit 1
# all peripherals, with their default prefixes
"$out/svd2mote" "$t/mini.svd" >"$out/mini_all.out" 2>&1 || exit 1
grep -q '^pub reg PPB_VTOR @0xE000ED08' "$out/mini_all.out" || { echo "svd2mote: no PPB_VTOR"; exit 1; }
if "$out/svd2mote" "$t/bad.svd" >"$out/bad.out" 2>&1; then
	echo "svd2mote: bad.svd was accepted"
	exit 1
fi
grep -q 'fields A and B of P.R overlap' "$out/bad.out" || { cat "$out/bad.out"; exit 1; }
if "$out/svd2mote" "$t/mini.svd" NOPE >"$out/nope.out" 2>&1; then
	echo "svd2mote: an unknown peripheral was accepted"
	exit 1
fi
echo "svd2mote: mini.svd as expected, bad.svd refused"
