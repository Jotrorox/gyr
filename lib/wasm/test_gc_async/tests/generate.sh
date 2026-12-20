#!/bin/sh
# wasm-tools 1.263 parses the old GC option. Replace only the draft opcodes
# and options in the canonical function sections, retaining section lengths.
set -eu
cd "$(dirname "$0")"
wasm-tools parse buffers.wat | wasm-tools strip -a -o buffers.wasm
for i in 25 30 37 42 50 53; do
    printf '\010' | dd of=buffers.wasm bs=1 seek="$i" conv=notrunc 2>/dev/null
done
printf '\106\107' | dd of=buffers.wasm bs=1 seek=46 conv=notrunc 2>/dev/null
printf '\110\001\010\036' | dd of=buffers.wasm bs=1 seek=55 conv=notrunc 2>/dev/null
wasm-tools parse arrays.wat | wasm-tools strip -a -o arrays.wasm
printf '\103\000\001\104\000\000\105\002\000' | dd of=arrays.wasm bs=1 seek=96 conv=notrunc 2>/dev/null
wasm-tools parse mixed.wat | wasm-tools strip -a -o mixed.wasm
for i in 33 346; do
    printf '\010' | dd of=mixed.wasm bs=1 seek="$i" conv=notrunc 2>/dev/null
done
