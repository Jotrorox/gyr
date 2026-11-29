#!/bin/sh
# CI's debuggers job (docs/debug.md §10): the GNU tools' cross-checks of
# gyr's ELF files with nothing skipped — test/dwarf.sh with readelf and
# objdump, test/debug.sh with gdb-multiarch stopping at a source line of
# the gate on gyr sim --gdb. The job installs gdb-multiarch and
# binutils-arm-none-eabi first; test/run.sh runs both scripts too, and
# skips what the machine does not have.
#
# usage: test/debuggers.sh   (builds into build-debuggers/)

set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/test/meson.sh"
meson_build "$root/build-debuggers"
REQUIRE_READELF=1 sh "$root/test/dwarf.sh" "$root/build-debuggers/gyr" "$root"
REQUIRE_GDB=1 sh "$root/test/debug.sh" "$root/build-debuggers/gyr" "$root" "$root/build-debuggers"
sh "$root/test/debug/host.sh" "$root/build-debuggers/gyr" "$root"
