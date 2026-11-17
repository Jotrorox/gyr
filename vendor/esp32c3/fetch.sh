#!/bin/sh
# Downloads the BLE controller's and the Wi-Fi driver's files of
# vendor/esp32c3/README.md again, from the commits it names, into a
# temporary directory, checks each against the SHA-256 there, and copies
# it here (docs/blob_osi.md §2, docs/wifi.md §2); the mask ROM's ELF file
# from esp-rom-elfs's release archive, the archive and the member each
# checked (docs/sim_esp.md §14).
# Needs curl; not in the suite. `sh vendor/esp32c3/fetch.sh --check`
# only compares what is here with the downloads.
set -eu
cd "$(dirname "$0")"
check=0
[ "${1:-}" = --check ] && check=1
BT=https://raw.githubusercontent.com/espressif/esp32c3-bt-lib/aaf54a5f7e122db70b4a7ff02d2617858d43f649
PHY=https://raw.githubusercontent.com/espressif/esp-phy-lib/aa6bac1e0a83ea70fa3f03a72041efddaeb7b898
WIFI=https://raw.githubusercontent.com/espressif/esp32-wifi-lib/3b8d9c40491730667c835dcbb03e1c224ba19941
COEX=https://raw.githubusercontent.com/espressif/esp-coex-lib/bd19cd56bc0831a33d1fcad338f32859f6fd7d45
IDF=https://raw.githubusercontent.com/espressif/esp-idf/4c2820d377d1375e787bcef612f0c32c1427d183/components/esp_rom/esp32c3/ld
tmp=$(mktemp -d "${TMPDIR:-/tmp}/motevendor.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
sha() { shasum -a 256 "$1" 2>/dev/null | cut -d' ' -f1 || sha256sum "$1" | cut -d' ' -f1; }
fail=0
get() {   # url, file here, sha256 [archive: unpacked into $tmp/rom-elfs, not kept]
	mkdir -p "$tmp/$(dirname "$2")"
	curl -sSfL -o "$tmp/$2" "$1"
	got=$(sha "$tmp/$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL  $2: sha256 $got, README.md says $3" >&2
		fail=1
	elif [ "${4:-}" = archive ]; then
		mkdir -p "$tmp/rom-elfs"
		tar -xzf "$tmp/$2" -C "$tmp/rom-elfs" esp32c3_rev3_rom.elf
		echo "ok    $2 (not kept)"
	elif [ $check = 1 ]; then
		if cmp -s "$tmp/$2" "$2"; then echo "ok    $2"; else echo "FAIL  $2 differs" >&2; fail=1; fi
	else
		mkdir -p "$(dirname "$2")"
		cp "$tmp/$2" "$2"
		echo "ok    $2"
	fi
}
get "$BT/esp32c3/libbtdm_app.a" libbtdm_app.a 862024b1918e4092178e27243949f16a0c29ede026acaba2e21dd9b08ad21c69
get "$PHY/esp32c3/libphy.a" libphy.a accd52c10adcdbd563bbef389fc1955d6e24c4ac1753d2a8a00dc6b8776c91ee
get "$PHY/esp32c3/libbtbb.a" libbtbb.a ff92c13d19f46438b611acec6c1fd397b63bce4a90fdb0c46a953e31de0602fa
get "$IDF/esp32c3.rom.ld" rom/esp32c3.rom.ld 41b5bff9b2410ef608c048a188944953d25357bdf485344af8d5459cdb29d629
get "$IDF/esp32c3.rom.bt_funcs.ld" rom/esp32c3.rom.bt_funcs.ld 7afb3e25bb4afaebf1e2f57d4b07f801a93839c43ecacb7c12391c30c41319b8
get "$IDF/esp32c3.rom.eco3.ld" rom/esp32c3.rom.eco3.ld da03bcb48016c2c7c4cc776adcf66fb87356787e4c8d4e0ad64d72a2a454696a
get "$IDF/esp32c3.rom.eco3_bt_funcs.ld" rom/esp32c3.rom.eco3_bt_funcs.ld 6670aade1ba313d0bb037627b1717b15579f3ae7f4ff528e220488021468bb37
get "$IDF/esp32c3.rom.libgcc.ld" rom/esp32c3.rom.libgcc.ld 5f39f099ad408b7500408684be32f12e0a6b88a7cf2a6457597af81ab485c775
get "$IDF/esp32c3.rom.newlib.ld" rom/esp32c3.rom.newlib.ld 5da934f9438f78de8798a637c502e3ec0f7f26bd9b9da38748277d3a659bc462
get "$WIFI/esp32c3/libnet80211.a" libnet80211.a 9941800cb856ca46e229f975fcf62c6ad503725b7d6ddd8d6349fb8d4bb07f47
get "$WIFI/esp32c3/libpp.a" libpp.a 61da73d6fa45106acf22081665ad2d962cf05c8a0a8e11df7e77d1c189730d50
get "$WIFI/esp32c3/libcore.a" libcore.a 8660e69ad35c6ae2b64597a243ad8ffa1668c7682f30314793074e21e57b7221
get "$COEX/esp32c3/libcoexist.a" libcoexist.a c3325dcc7db68bfb8ee74abf0ea2f83e51ae49ab693b557e0b1924e81a93000f
get "$BT/LICENSE" LICENSE cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30
# the mask ROM: one member of the release archive
ROMELFS=https://github.com/espressif/esp-rom-elfs
get "$ROMELFS/releases/download/20241011/esp-rom-elfs-20241011.tar.gz" esp-rom-elfs-20241011.tar.gz \
	921f000164a421c7628fbfee55b173384aafaa51883adc65cd27bf9b0af9e9a9 archive
get "file://$tmp/rom-elfs/esp32c3_rev3_rom.elf" rom/esp32c3_rev3_rom.elf \
	19ac22e08707df926fb0cf4c54795d4067b983fae8635f396ded173a6d78fc3c
get "https://raw.githubusercontent.com/espressif/esp-rom-elfs/37b4a88f50e151f1b9e0d6c5409471035ea0ea37/LICENSE" \
	rom/LICENSE c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4
exit $fail
