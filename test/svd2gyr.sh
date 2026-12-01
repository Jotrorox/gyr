#!/bin/sh
# The test of tools/svd2gyr (docs/manifest.md §16.4): takes the one meson
# built into BUILD_DIR, converts test/tools/mini.svd and compares the result with
# mini.expected, and checks that bad.svd (overlapping fields) is refused
# with its message; the same for dim.svd (register arrays) and baddim.svd
# (a dimIndex that does not count its elements), and for cluster.svd
# (Nordic's clusters and cluster arrays) and badcluster.svd (a cluster
# array without a dim). UPDATE=1 rewrites mini.expected, dim.expected and
# cluster.expected.
#
#   test/svd2gyr.sh BUILD_DIR
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: test/svd2gyr.sh BUILD_DIR}
[ -x "$out/svd2gyr" ] || { echo "svd2gyr.sh: no $out/svd2gyr (meson builds it beside gyr)"; exit 1; }
t=$root/test/tools
"$out/svd2gyr" "$t/mini.svd" UART0 UART1 TIMER PPB= >"$out/mini.out" 2>&1 || { cat "$out/mini.out"; exit 1; }
if [ "${UPDATE:-}" = 1 ]; then
	cp "$out/mini.out" "$t/mini.expected"
fi
diff -u "$t/mini.expected" "$out/mini.out" || exit 1
# all peripherals, with their default prefixes
"$out/svd2gyr" "$t/mini.svd" >"$out/mini_all.out" 2>&1 || exit 1
grep -q '^pub reg PPB_VTOR @0xE000ED08' "$out/mini_all.out" || { echo "svd2gyr: no PPB_VTOR"; exit 1; }
if "$out/svd2gyr" "$t/bad.svd" >"$out/bad.out" 2>&1; then
	echo "svd2gyr: bad.svd was accepted"
	exit 1
fi
grep -q 'fields A and B of P.R overlap' "$out/bad.out" || { cat "$out/bad.out"; exit 1; }
if "$out/svd2gyr" "$t/mini.svd" NOPE >"$out/nope.out" 2>&1; then
	echo "svd2gyr: an unknown peripheral was accepted"
	exit 1
fi
"$out/svd2gyr" "$t/dim.svd" >"$out/dim.out" 2>&1 || { cat "$out/dim.out"; exit 1; }
if [ "${UPDATE:-}" = 1 ]; then
	cp "$out/dim.out" "$t/dim.expected"
fi
diff -u "$t/dim.expected" "$out/dim.out" || exit 1
if "$out/svd2gyr" "$t/baddim.svd" >"$out/baddim.out" 2>&1; then
	echo "svd2gyr: baddim.svd was accepted"
	exit 1
fi
grep -q "the dimIndex '2-5' of CH%s_CONF does not count its 2 elements" "$out/baddim.out" ||
	{ cat "$out/baddim.out"; exit 1; }
"$out/svd2gyr" "$t/cluster.svd" >"$out/cluster.out" 2>&1 || { cat "$out/cluster.out"; exit 1; }
if [ "${UPDATE:-}" = 1 ]; then
	cp "$out/cluster.out" "$t/cluster.expected"
fi
diff -u "$t/cluster.expected" "$out/cluster.out" || exit 1
if "$out/svd2gyr" "$t/badcluster.svd" >"$out/badcluster.out" 2>&1; then
	echo "svd2gyr: badcluster.svd was accepted"
	exit 1
fi
grep -q 'cluster RAM\[%s\] has %s in its name and no dim' "$out/badcluster.out" ||
	{ cat "$out/badcluster.out"; exit 1; }
echo "svd2gyr: mini.svd, dim.svd and cluster.svd as expected, bad.svd, baddim.svd and badcluster.svd refused"
