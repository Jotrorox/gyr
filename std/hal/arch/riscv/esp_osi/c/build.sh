#!/bin/sh
# Builds libesp_osi.a, the blob OS layer's C half (docs/blob_osi.md §3),
# from esp_osi.c, bt.c, vhci.c and switch.S, and libphy_stub.a, the simulator's
# stand-in for the PHY (§6.3), from phy_stub.c, with Homebrew LLVM's clang for the
# ESP32-C3's core (rv32imc, ilp32), once and not in the suite: the archive
# is committed beside its sources, so the suite needs no cross compiler
# (AGENTS.md, "Tests"). Run it after changing either file, then
# `sh test/blob_osi/run.sh build/gyr .` and commit the archive.
set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "build.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags="--target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -mno-relax -Os -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror"
"$LLVM/clang" $flags -c -o "$tmp/esp_osi.o" esp_osi.c
"$LLVM/clang" $flags -c -o "$tmp/bt.o" bt.c
"$LLVM/clang" $flags -c -o "$tmp/vhci.o" vhci.c
"$LLVM/clang" $flags -c -o "$tmp/switch.o" switch.S
"$LLVM/clang" $flags -c -o "$tmp/phy_stub.o" phy_stub.c
rm -f libesp_osi.a libphy_stub.a
# llvm-ar with D: no timestamps, uids or modes, so the archive is the same
# bytes on every machine (its hash is in the gyr.lock of each project)
"$LLVM/llvm-ar" rcsD libesp_osi.a "$tmp/esp_osi.o" "$tmp/bt.o" "$tmp/vhci.o" "$tmp/switch.o"
"$LLVM/llvm-ar" rcsD libphy_stub.a "$tmp/phy_stub.o"
shasum -a 256 libesp_osi.a libphy_stub.a 2>/dev/null || sha256sum libesp_osi.a libphy_stub.a
