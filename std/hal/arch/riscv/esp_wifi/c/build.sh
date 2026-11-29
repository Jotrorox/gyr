#!/bin/sh
# Builds libesp_wifi.a, the Wi-Fi half of the blob OS layer's C half
# (docs/wifi.md §3), from wifi.c, with Homebrew LLVM's clang for the
# ESP32-C3's core (rv32imc, ilp32), once and not in the suite: the archive
# is committed beside its source, so the suite needs no cross compiler
# (AGENTS.md, "Tests"). idf/wifi_os_adapter.h is ESP-IDF's, included as it
# is; its sdkconfig.h is the hand-written one of test/cparse/vendor. Run
# it after changing wifi.c, then `sh test/wifi/run.sh build/gyr .` and commit
# the archive.
set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "build.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags="--target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -mno-relax -Os -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror"
"$LLVM/clang" $flags -I ../../../../../../test/cparse/vendor/hand/esp-idf -c -o "$tmp/wifi.o" wifi.c
rm -f libesp_wifi.a
# llvm-ar with D: the same bytes on every machine (its hash is in the
# gyr.lock of each project that names it)
"$LLVM/llvm-ar" rcsD libesp_wifi.a "$tmp/wifi.o"
shasum -a 256 libesp_wifi.a 2>/dev/null || sha256sum libesp_wifi.a
