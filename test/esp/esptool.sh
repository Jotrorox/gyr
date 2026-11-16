#!/bin/sh
# An optional cross-check of the ESP32 image writer against Espressif's
# own tool (docs/esp.md §10): esptool's image_info must find the checksum and the validation hash of an image mote builds valid,
# for both chips. The suite does not need esptool: without it this skips,
# saying why, and exits 0.
#
# usage: test/esp/esptool.sh MOTE ROOT
set -u
mote=$1
root=$(cd "$2" && pwd)
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
tool=
for t in esptool.py esptool; do
	command -v "$t" >/dev/null 2>&1 && { tool=$t; break; }
done
if [ -z "$tool" ]; then
	echo "esptool.sh: skipped: esptool.py is not installed (the suite needs none; test_esp checks the layout by hand)"
	exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-esptool.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
for pair in "esp32c3 test/esp/proj/app.espimg" "esp32c6 test/esp/c6.espimg"; do
	set -- $pair
	(cd "$root" && "$mote" build "$2" -o "$tmp/$1.bin") >/dev/null 2>&1 || { echo "esptool.sh: mote build $2 failed"; fail=1; continue; }
	"$tool" --chip "$1" image_info --version 2 "$tmp/$1.bin" >"$tmp/info" 2>&1 || { echo "esptool.sh: $tool refused $1.bin:"; cat "$tmp/info"; fail=1; continue; }
	grep -qi "checksum: .*(valid)" "$tmp/info" || { echo "esptool.sh: $1.bin: $tool does not find the checksum valid:"; cat "$tmp/info"; fail=1; }
	grep -qi "validation hash: .*(valid)" "$tmp/info" || { echo "esptool.sh: $1.bin: $tool does not find the appended hash valid:"; cat "$tmp/info"; fail=1; }
done
# esp-idf's gen_esp32part.py is not run: the partition table's bytes are
# written out by hand in test/esp.sh and test_esp, from esp-idf's documentation
[ $fail -eq 0 ] && echo "esptool.sh: ok ($tool)"
exit $fail
