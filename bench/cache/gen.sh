#!/bin/sh
# A synthetic Gyr project for the build-time gates (docs/cache.md §7,
# Phase 4 task 86): DIR/gyr.toml for a host, DIR/src/main.gyr, and NMODS
# modules DIR/src/mK/mK.gyr of NFNS functions each. Module K uses module
# K-1 and module K-7, so the call graph is a chain 200 modules deep with
# cross links, and main calls every function of the last eight modules,
# which reach every function of the project. Each function loops,
# branches, matches, builds a struct, calls a private helper and two
# functions of the modules it uses; each module also has a static, and a
# function that fills a buffer through a reference and returns a
# reference into it, so the root pass has summaries to make.
#
#   bench/cache/gen.sh DIR [NMODS] [NFNS]   (defaults: 190 modules of 23
#                                            functions, about 100 000 lines)
#
# DIR is removed first. Prints the number of lines written.

set -eu
dir=${1:?usage: gen.sh DIR [NMODS] [NFNS]}
nm=${2:-190}
nf=${3:-23}
rm -rf "$dir"
mkdir -p "$dir/src"
cat >"$dir/gyr.toml" <<EOF
# a synthetic project of bench/cache/gen.sh: $nm modules of $nf functions
[project]
name = "synth"

[target]
host = "linux-aarch64"
EOF
i=0
while [ "$i" -lt "$nm" ]; do
	mkdir -p "$dir/src/m$i"
	i=$((i + 1))
done
awk -v dir="$dir" -v nm="$nm" -v nf="$nf" 'BEGIN {
	for (i = 0; i < nm; i++) {
		f = dir "/src/m" i "/m" i ".gyr"
		printf "// module m%d of the synthetic project (bench/cache/gen.sh)\n", i > f
		if (i > 0) printf "use m%d\n", i - 1 > f
		if (i > 7) printf "use m%d\n", i - 7 > f
		printf "\npub struct P%d { a: u32, b: u32, c: i32 }\n\n", i > f
		printf "static var calls: u32 = 0\n\n" > f
		printf "// fills b from x and returns a reference to its largest byte\n" > f
		printf "pub fn fill(b: &mut [u8; 16], x: u32) -> &u8 {\n" > f
		printf "    var k: u32 = 0\n" > f
		printf "    var best: u32 = 0\n" > f
		printf "    while k < 16 {\n" > f
		printf "        b[k] = ((x >> (k & 7)) + k * %d) as u8\n", i % 13 + 1 > f
		printf "        if b[k] > b[best] { best = k }\n" > f
		printf "        k += 1\n" > f
		printf "    }\n" > f
		if (i > 0) printf "    let r = m%d.fill(b, x ^ %d)\n", i - 1, i > f
		else printf "    let r = &b[0]\n" > f
		printf "    let rv: u8 = r\n" > f
		printf "    if rv > b[best] { return r }\n" > f
		printf "    &b[best]\n" > f
		printf "}\n\n" > f
		for (j = 0; j < nf; j++) {
			printf "pub fn f%d(x: u32, y: u32) -> u32 {\n", j > f
			printf "    var acc: u32 = x ^ %d\n", j * 7 + i > f
			printf "    var k: u32 = 0\n" > f
			printf "    while k < (y & 15) {\n" > f
			printf "        acc = acc * 31 + k\n" > f
			printf "        if acc & 1 == 0 { acc = acc >> 1 } else { acc = acc + %d }\n", j + 1 > f
			printf "        k += 1\n" > f
			printf "    }\n" > f
			printf "    calls = calls + 1\n" > f
			printf "    let p = P%d { a: acc, b: y, c: %d }\n", i, j > f
			printf "    let q = g%d(p)\n", j > f
			if (i > 0) printf "    let r = m%d.f%d(q, x)\n", i - 1, j > f
			else printf "    let r = q + x\n" > f
			if (i > 7) printf "    let s = m%d.f%d(r, y)\n", i - 7, (j + 3) % nf > f
			else printf "    let s = r ^ y\n" > f
			printf "    match s %% 3 {\n" > f
			printf "        0 => s + 1,\n" > f
			printf "        1 => s * 3,\n" > f
			printf "        _ => s - (x & 7),\n" > f
			printf "    }\n" > f
			printf "}\n\n" > f
			printf "fn g%d(p: P%d) -> u32 { p.a + p.b * 3 + (p.c as u32) }\n", j, i > f
			if (j + 1 < nf) printf "\n" > f
		}
		close(f)
	}
	f = dir "/src/main.gyr"
	print "// the synthetic project'"'"'s main (bench/cache/gen.sh)" > f
	print "use os.stdio" > f
	print "use std.fmt" > f
	lo = nm - 8 < 0 ? 0 : nm - 8
	for (i = lo; i < nm; i++) printf "use m%d\n", i > f
	print "" > f
	print "fn main() {" > f
	print "    var t: u32 = 0" > f
	print "    var buf: [u8; 16] = [0; 16]" > f
	printf "    let big: u8 = m%d.fill(&mut buf, 7)\n", nm - 1 > f
	print "    t = t + (big as u32)" > f
	for (i = lo; i < nm; i++)
		for (j = 0; j < nf; j++)
			printf "    t = t ^ m%d.f%d(t, %d)\n", i, j, j > f
	print "    var b: [u8; 32] = [0; 32]" > f
	print "    let n = fmt.write(&mut b, \"{}\\n\", t).unwrap()" > f
	print "    stdio.out(&b[0..n])" > f
	print "}" > f
}'
cat "$dir"/src/*.gyr "$dir"/src/m*/*.gyr | wc -l | tr -d ' '
