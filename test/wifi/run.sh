#!/bin/sh
# The Wi-Fi driver's link and the layer's C half (docs/wifi.md §2, §3,
# §10):
#
#   unresolved_*   the unresolved-symbol list of Espressif's C3 Wi-Fi as it
#                  grows and shrinks: its archives alone (the mask ROM's
#                  functions, the OS ESP-IDF would be, the mesh), with the
#                  ROM's symbol files, with the layer's C halves (the
#                  gyr_osi_*, gyr_wifi_* and gyr_wpa_* callbacks the
#                  Gyr side writes); the gate's program takes it to none
#                  (the golden case test/hw/esp32c3/web/web.gyr)
#   blob           the driver's bytes as linked: the inputs with their
#                  hashes and the regions
#   md5            the MD5 prefixes of the headers the C half follows, as
#                  the archives carry them (ESP-IDF's test_md5.sh) and as
#                  c/wifi.c hands them to the driver
#   layout         the configuration structs as `gyr cparse` lays out
#                  test/cparse/vendor's esp_wifi.h: the offsets c/wifi.c's
#                  _Static_asserts state
#
#   sh test/wifi/run.sh build/gyr .        (UPDATE=1 rewrites expected/)
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyrwifi.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
E=$root/test/wifi/expected
golden() {   # name, command…: run from the tree's root
	n=$1
	shift
	set +e
	(cd "$root" && "$@") >"$tmp/out" 2>"$tmp/err"
	rc=$?
	set -e
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			sed "s#$tmp/##g" "$tmp/err"
		fi
		echo "--- exit $rc"
	} >"$tmp/$n.txt"
	if [ "${UPDATE:-}" = 1 ]; then
		cp "$tmp/$n.txt" "$E/$n.txt"
		echo "UPDATED $n"
	elif cmp -s "$tmp/$n.txt" "$E/$n.txt"; then
		echo "ok    $n"
	else
		echo "FAIL  $n" >&2
		diff "$E/$n.txt" "$tmp/$n.txt" >&2 || true
		fail=1
	fi
}
V=vendor/esp32c3
W=std/hal/arch/riscv/esp_wifi/c/libesp_wifi.a
OSI=std/hal/arch/riscv/esp_osi/c/libesp_osi.a
ARCH="$V/libnet80211.a $V/libpp.a $V/libcore.a $V/libcoexist.a $V/libphy.a"
ROM="--symbols $V/rom/esp32c3.rom.ld --symbols $V/rom/esp32c3.rom.eco3.ld --symbols $V/rom/esp32c3.rom.libgcc.ld --symbols $V/rom/esp32c3.rom.newlib.ld"
# what the layer calls of the driver, the coexistence scheduler and the PHY
WANT="--want esp_wifi_init_internal --want esp_wifi_set_mode --want esp_wifi_start
--want esp_wifi_set_config --want esp_wifi_connect_internal --want esp_wifi_disconnect_internal
--want esp_wifi_set_ps --want esp_wifi_internal_reg_rxcb --want esp_wifi_internal_free_rx_buffer
--want esp_wifi_register_wpa_cb_internal --want esp_wifi_register_eapol_txdonecb_internal
--want esp_wifi_internal_osi_funcs_md5_check --want esp_wifi_internal_crypto_funcs_md5_check
--want esp_wifi_internal_supplicant_header_md5_check --want esp_wifi_internal_tx
--want esp_wifi_set_sta_key_internal --want esp_wifi_set_appie_internal
--want esp_wifi_sta_connect_internal --want esp_wifi_auth_done_internal
--want esp_wifi_get_macaddr_internal --want esp_coex_adapter_register --want coex_pre_init
--want register_chipv7_phy --want phy_wifi_enable_set"
# and what the Gyr side calls of the C halves
CWANT="--want esp_wifi_api_spawn --want esp_wifi_set_sta --want esp_wifi_isr --want esp_wifi_timer_fire
--want esp_osi_resume --want esp_osi_heap_size"
# shellcheck disable=SC2086
golden unresolved_archives "$gyr" link --isa rv32 $WANT $ARCH
# shellcheck disable=SC2086
golden unresolved_rom "$gyr" link --isa rv32 $WANT $ROM $ARCH
# shellcheck disable=SC2086
golden unresolved_osi "$gyr" link --isa rv32 $WANT $CWANT --heap 98304 $ROM $ARCH $W $OSI
# every callback at a made-up address: the regions of the whole blob
defs=""
for f in $(sed -n 's/^  \(gyr_[a-z0-9_]*\): wanted by.*/\1/p' "$tmp/unresolved_osi.txt"); do
	defs="$defs --define $f=0x42100000"
done
# shellcheck disable=SC2086
(cd "$root" && "$gyr" link --isa rv32 --flash 0x42000000 --data 0x3fc80000 --map $WANT $CWANT \
	$defs --heap 98304 $ROM $ARCH $W $OSI) >"$tmp/blob.map" 2>&1 || { cat "$tmp/blob.map" >&2; fail=1; }
sed -n '1,/^libnet80211/p' "$tmp/blob.map" | sed '$d' >"$tmp/blob.head"
golden blob cat "$tmp/blob.head"
# the headers' MD5 prefixes: in the archive, and in c/wifi.c
I=std/hal/arch/riscv/esp_wifi/c
md5of() { (md5 -q "$1" 2>/dev/null || md5sum "$1" | cut -d' ' -f1) | cut -c1-7; }
{
	for h in "$I/idf/wifi_os_adapter.h MD5_OSI" "$I/idf/esp_wifi_driver.h MD5_SUPPLICANT" \
		"test/cparse/vendor/esp-idf/components/esp_wifi/include/esp_wifi_crypto_types.h MD5_CRYPTO"; do
		set -- $h
		m=$(md5of "$root/$1")
		inlib=no
		LC_ALL=C grep -a -q "$m" "$root/$V/libnet80211.a" && inlib=yes
		inc=$(sed -n "s/^#define $2 \"\\([0-9a-f]*\\)\"$/\\1/p" "$root/$I/wifi.c")
		echo "$1: $m; in libnet80211.a: $inlib; c/wifi.c's $2: $inc"
	done
} >"$tmp/md5.out"
golden md5 cat "$tmp/md5.out"
# the configuration structs c/wifi.c declares, as the C parser lays them out
. "$root/test/cparse/vendor/config.sh"
# shellcheck disable=SC2046
(cd "$root" && "$gyr" cparse $(esp_args test/cparse/vendor/esp-idf test/cparse/vendor/hand/esp-idf)) \
	>"$tmp/cparse.out" 2>&1 || true
awk '/^test.*: struct <anon [0-9]+>: size/ { keep = 0; buf = $0 "\n"; next }
	/^ / && buf != "" { buf = buf $0 "\n"; next }
	/typedef (wifi_init_config_t|wifi_sta_config_t|wifi_scan_threshold_t|wifi_event_sta_disconnected_t) =/ {
		sub(/^.*typedef /, "typedef "); printf "%s", buf; print; buf = ""; next }
	{ buf = "" }' "$tmp/cparse.out" | sed 's/^test[^ ]*: //' >"$tmp/layout.out"
golden layout cat "$tmp/layout.out"
exit $fail
