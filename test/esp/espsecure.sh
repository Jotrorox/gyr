#!/bin/sh
# An optional cross-check of mote's Secure Boot V2 signing against
# Espressif's own signer (docs/esp.md §13.9): espsecure.py of esptool
# verifies what mote signs, mote verifies what espsecure.py signs, the two
# tools' blocks agree in every byte the random salt does not reach, the
# key digests agree, and esptool's image writer with secure_pad = "2"
# makes mote's padded image. The suite does not need esptool: without it
# this skips, saying why, and exits 0.
#
# usage: test/esp/espsecure.sh MOTE ROOT
#        (ESPSECURE: espsecure.py, default the one on PATH; the Python that
#        has the esptool module is taken from its first line)
set -u
mote=$1
root=$(cd "$2" && pwd)
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
tool=${ESPSECURE:-}
if [ -z "$tool" ]; then
	for t in espsecure.py espsecure; do
		command -v "$t" >/dev/null 2>&1 && { tool=$(command -v "$t"); break; }
	done
fi
if [ -z "$tool" ] || [ ! -x "$tool" ]; then
	echo "espsecure.sh: skipped: espsecure.py is not installed (the suite needs none; test_esp_secure and test/esp.sh check the format against Espressif's documentation)"
	exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-espsecure.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "espsecure.sh: $*"
	fail=1
}
# test keys, with the mode a signing key must have
cp "$root/test/crypto/test3072.pem" "$tmp/k1.pem"
cp "$root/test/crypto/second3072.pem" "$tmp/k2.pem"
chmod 600 "$tmp/k1.pem" "$tmp/k2.pem"
cd "$root" || exit 2

# 1. espsecure verifies mote's signed application and bootloader
"$mote" build --secure --key "$tmp/k1.pem" test/esp/proj/app.espimg -o "$tmp/app.bin" >/dev/null 2>&1 ||
	no "mote build --secure of the application failed"
"$mote" build --secure --key "$tmp/k1.pem" vendor/esp32c3/bootloader.bin -o "$tmp/boot.bin" >/dev/null 2>&1 ||
	no "mote build --secure of the bootloader failed"
for f in app boot; do
	"$tool" verify_signature --version 2 --keyfile "$tmp/k1.pem" "$tmp/$f.bin" >"$tmp/out" 2>&1 &&
		grep -q "Signature block 0 verification successful" "$tmp/out" ||
		{ no "espsecure.py does not verify mote's $f.bin:"; cat "$tmp/out"; }
	"$tool" verify_signature --version 2 --keyfile "$tmp/k2.pem" "$tmp/$f.bin" >"$tmp/out" 2>&1 &&
		no "espsecure.py verifies mote's $f.bin under a key that did not sign it"
done
# a second block appended by mote: each key verifies
"$mote" build --secure --key "$tmp/k2.pem" "$tmp/app.bin" -o "$tmp/app2.bin" >/dev/null 2>&1 ||
	no "mote did not append a second block"
for k in k1 k2; do
	"$tool" verify_signature --version 2 --keyfile "$tmp/$k.pem" "$tmp/app2.bin" >"$tmp/out" 2>&1 ||
		{ no "espsecure.py does not verify mote's two-block image under $k:"; cat "$tmp/out"; }
done
"$tool" signature_info_v2 "$tmp/app2.bin" >"$tmp/out" 2>&1 || { no "espsecure.py signature_info_v2 fails:"; cat "$tmp/out"; }

# 2. the content: mote's padded image is what esptool's writer makes with
# secure_pad = "2" of the same segments (esptool's module, the Python of
# espsecure.py's first line)
py=$(sed -n '1s/^#! *//p' "$tool")
[ -x "$py" ] || py=python3
"$mote" build test/esp/pad.espimg -o "$tmp/pad.bin" >/dev/null 2>&1 || no "mote build test/esp/pad.espimg failed"
"$mote" build --secure --key "$tmp/k1.pem" test/esp/pad.espimg -o "$tmp/pad.signed.bin" >/dev/null 2>&1 ||
	no "mote build --secure test/esp/pad.espimg failed"
cat >"$tmp/pad.py" <<'EOF'
import sys
from esptool.bin_image import ESP32C3FirmwareImage, ImageSegment
src, dst = sys.argv[1], sys.argv[2]
with open(src, "rb") as f:
    old = ESP32C3FirmwareImage(f)
new = ESP32C3FirmwareImage()
for name in ("entrypoint", "flash_mode", "flash_size_freq", "min_rev", "min_rev_full",
             "max_rev_full", "wp_pin", "chip_id"):
    if hasattr(old, name):
        setattr(new, name, getattr(old, name))
new.segments = [ImageSegment(s.addr, s.data) for s in old.segments if s.addr != 0]
new.secure_pad = "2"
new.save(dst)
EOF
if "$py" "$tmp/pad.py" "$tmp/pad.bin" "$tmp/pad.esptool.bin" >"$tmp/out" 2>&1; then
	size=$(($(wc -c <"$tmp/pad.signed.bin") - 4096))
	head -c "$size" "$tmp/pad.signed.bin" | cmp - "$tmp/pad.esptool.bin" ||
		no "mote's secure padding is not esptool's (secure_pad = \"2\")"
else
	no "esptool's image writer could not be run:"
	cat "$tmp/out"
fi

# 3. espsecure signs the same content: mote verifies it, and the blocks
# agree in everything but the signature (random salt) and the CRC over it
head -c "$size" "$tmp/pad.signed.bin" >"$tmp/content.bin"
"$tool" sign_data --version 2 --keyfile "$tmp/k1.pem" --output "$tmp/theirs.bin" "$tmp/content.bin" >"$tmp/out" 2>&1 ||
	{ no "espsecure.py sign_data failed:"; cat "$tmp/out"; }
"$mote" flash --dry-run --secure --key "$tmp/k1.pem" "$tmp/theirs.bin" >"$tmp/out" 2>&1 &&
	grep -q "signature block 0: RSA-3072, key digest .*, verified" "$tmp/out" && grep -q "(signed already)" "$tmp/out" ||
	{ no "mote does not verify what espsecure.py signed:"; cat "$tmp/out"; }
"$mote" crypto dump-block "$tmp/theirs.bin" >"$tmp/out" 2>&1 || { no "mote crypto dump-block refuses espsecure.py's image:"; cat "$tmp/out"; }
[ "$(wc -c <"$tmp/theirs.bin")" -eq "$(wc -c <"$tmp/pad.signed.bin")" ] || no "the two signed images differ in length"
# bytes 0..811 of the block: magic, version, digest, n, e, R, M'
dd if="$tmp/theirs.bin" bs=1 skip="$size" count=812 2>/dev/null >"$tmp/theirs.head"
dd if="$tmp/pad.signed.bin" bs=1 skip="$size" count=812 2>/dev/null | cmp - "$tmp/theirs.head" ||
	no "mote's block and espsecure.py's differ before the signature"
# the rest of the sector after the block: 0xFF in both
dd if="$tmp/theirs.bin" bs=1 skip=$((size + 1216)) 2>/dev/null >"$tmp/theirs.tail"
dd if="$tmp/pad.signed.bin" bs=1 skip=$((size + 1216)) 2>/dev/null | cmp - "$tmp/theirs.tail" ||
	no "the sectors differ after the block"
# espsecure pads a bootloader as mote does: its signed file and mote's
# agree up to the signature
"$tool" sign_data --version 2 --keyfile "$tmp/k1.pem" --output "$tmp/boot.theirs.bin" vendor/esp32c3/bootloader.bin >"$tmp/out" 2>&1 ||
	{ no "espsecure.py sign_data of the bootloader failed:"; cat "$tmp/out"; }
bsize=$(($(wc -c <"$tmp/boot.bin") - 4096 + 812))
head -c "$bsize" "$tmp/boot.bin" >"$tmp/boot.head"
head -c "$bsize" "$tmp/boot.theirs.bin" | cmp - "$tmp/boot.head" || no "mote's signed bootloader and espsecure.py's differ before the signature"
# mote appends to espsecure's image, espsecure to mote's
"$mote" build --secure --key "$tmp/k2.pem" "$tmp/theirs.bin" -o "$tmp/theirs2.bin" >/dev/null 2>&1 &&
	"$tool" verify_signature --version 2 --keyfile "$tmp/k2.pem" "$tmp/theirs2.bin" >"$tmp/out" 2>&1 ||
	{ no "a block mote appends to espsecure.py's image does not verify:"; cat "$tmp/out"; }
cp "$tmp/pad.signed.bin" "$tmp/ours2.bin"
"$tool" sign_data --version 2 --keyfile "$tmp/k2.pem" --append_signatures "$tmp/ours2.bin" >"$tmp/out" 2>&1 &&
	"$mote" flash --dry-run "$tmp/ours2.bin" >"$tmp/out" 2>&1 &&
	grep -q "signature block 1: RSA-3072, key digest .*, verified" "$tmp/out" ||
	{ no "mote does not verify a block espsecure.py appended to mote's image:"; cat "$tmp/out"; }

# 4. the key digest
"$tool" digest_sbv2_public_key --keyfile "$tmp/k1.pem" --output "$tmp/digest.bin" >"$tmp/out" 2>&1 ||
	{ no "espsecure.py digest_sbv2_public_key failed:"; cat "$tmp/out"; }
theirs=$(od -An -tx1 "$tmp/digest.bin" | tr -d ' \n')
"$mote" crypto key "$tmp/k1.pem" | grep -q "key digest = $theirs" || no "mote's key digest is not espsecure.py's ($theirs)"
"$mote" flash --dry-run "$tmp/app.bin" | grep -q "key digest $theirs, verified" ||
	no "the key digest of mote's dump is not espsecure.py's"

[ $fail -eq 0 ] && echo "espsecure.sh: ok ($("$tool" --help 2>/dev/null | sed -n 's/^espsecure.py v\([0-9.]*\).*/espsecure.py \1/p' | head -n 1))"
exit $fail
