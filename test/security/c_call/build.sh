#!/bin/sh
# Builds deep.o, the C object of test/security/c_call, for the RP2350's
# Cortex-M33 (docs/security.md §8). Needs arm-none-eabi-gcc; the suite
# does not run this: it reads the committed deep.o, whose hash mote.lock
# records.
#
#   test/security/c_call/build.sh
set -eu
cd "$(dirname "$0")"
${ARM_GCC:-arm-none-eabi-gcc} -mcpu=cortex-m33 -mthumb -mfloat-abi=soft -Os -ffreestanding \
	-fno-pic -fno-common -ffunction-sections -c deep.c -o deep.o
echo "built deep.o"
