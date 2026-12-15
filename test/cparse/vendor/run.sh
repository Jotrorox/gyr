#!/bin/sh
# The vendor-header test of the bundled C parser (docs/cparse.md §9): the
# ESP-IDF headers Phase 3 needs (esp_wifi.h, esp_bt.h, esp_err.h, esp_log.h
# and what they include, for the ESP32-C3) and the pico-sdk's hardware/*.h
# (for the RP2040 and the RP2350) are read without an error, and the
# skipped-declaration list of each run is golden. The headers are the
# subset fetch.sh copied here. POSIX sh.
#
# usage: test/cparse/vendor/run.sh GYR     (UPDATE=1 rewrites expected/)

set -u
export LC_ALL=C

[ $# -eq 1 ] || { echo "usage: run.sh GYR" >&2; exit 2; }
case $1 in /* | [A-Za-z]:/*) gyr=$1 ;; *) gyr=$(pwd)/$1 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
. "$here/config.sh"
cd "$here" || exit 2

tmp=$(mktemp -d "${TMPDIR:-/tmp}/cparse-vendor.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0

# check NAME ARGS...: no error, no warning, the skipped list as expected
check() {
	name=$1
	shift
	"$gyr" cparse "$@" --skipped >"$tmp/out" 2>"$tmp/err"
	rc=$?
	if [ "$rc" -ne 0 ] || [ -s "$tmp/err" ]; then
		echo "FAIL $name: gyr cparse exits $rc"
		head -n 20 "$tmp/err" | sed 's/^/  /'
		fail=1
		return
	fi
	if [ "${UPDATE:-}" = 1 ]; then
		mkdir -p expected
		cmp -s "$tmp/out" "expected/$name.skipped" || { cp "$tmp/out" "expected/$name.skipped"; echo "UPDATED expected/$name.skipped"; }
	elif ! cmp -s "$tmp/out" "expected/$name.skipped"; then
		echo "FAIL $name: the skipped list differs from expected/$name.skipped"
		diff -u "expected/$name.skipped" "$tmp/out" | sed '1,2d; s/^/  /' | head -n 40
		fail=1
		return
	fi
	echo "ok   $name: $(tail -n 1 "$tmp/out")"
}

# shellcheck disable=SC2046
check esp32c3 $(esp_args esp-idf hand/esp-idf)
# shellcheck disable=SC2046
check rp2040 $(pico_args pico-sdk hand/pico-sdk rp2040)
# shellcheck disable=SC2046
check rp2350 $(pico_args pico-sdk hand/pico-sdk rp2350)
exit $fail
