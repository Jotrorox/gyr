#!/bin/sh
# The fixtures use one-byte indices and put gc first in each option
# vector. wasm-tools 1.263 assembles the previous spelling of that byte.
set -eu
cd "$(dirname "$0")"
for src in *.wat; do
    out=${src%.wat}.wasm
    wasm-tools parse "$src" | wasm-tools strip -a -o "$out"
    starts=$(wasm-tools dump "$out" | awk '/options: \[Gc/ {print $1}')
    test -n "$starts"
    for start in $starts; do
        offset=$((start + 4))
        test "$(od -An -tu1 -j "$offset" -N 1 "$out" | tr -d ' ')" = 9
        printf '\010' | dd of="$out" bs=1 seek="$offset" conv=notrunc 2>/dev/null
    done
done
