#!/bin/sh
# mote's RSA against OpenSSL's (docs/crypto.md §9), each way:
#   - a signature mote makes with the test key verifies with
#       openssl dgst -sha256 -sigopt rsa_padding_mode:pss -verify
#     and one OpenSSL makes verifies with mote crypto verify;
#   - the signature in a Secure Boot V2 block mote makes verifies with the
#     command Espressif's documentation gives (openssl pkeyutl -verify
#     over the digest);
#   - the modulus mote reads from the key is the one OpenSSL prints;
#   - the same both ways with keys OpenSSL makes now, of 2048, 3072 and
#     4096 bits (RSA_MAX_BITS), in PKCS#1 and PKCS#8 form.
# Skipped (exit 0) when no openssl is on PATH (OPENSSL names another).
#
# usage: test/crypto/openssl.sh MOTE ROOT

set -u
export LC_ALL=C
mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
root=$(cd "$root" && pwd -P) || exit 2
ossl=${OPENSSL:-openssl}
if ! command -v "$ossl" >/dev/null 2>&1; then
	echo "crypto/openssl.sh: no openssl on PATH; the cross-check with OpenSSL is skipped"
	exit 0
fi
here=$root/test/crypto
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-openssl.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "crypto/openssl.sh: $*"
	fail=1
}
pss="-sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:32"

# both_ways KEY PUB FILE: mote signs and OpenSSL verifies; OpenSSL signs
# and mote verifies.
both_ways() {
	"$mote" crypto sign --key "$1" -o "$tmp/sig.mote" "$3" >/dev/null 2>"$tmp/err" ||
		{ no "mote crypto sign --key $1 failed: $(cat "$tmp/err")"; return; }
	# shellcheck disable=SC2086
	"$ossl" dgst -sha256 $pss -verify "$2" -signature "$tmp/sig.mote" "$3" >"$tmp/out" 2>&1 ||
		no "openssl does not verify mote's signature by $1: $(cat "$tmp/out")"
	# shellcheck disable=SC2086
	"$ossl" dgst -sha256 $pss -sign "$1" -out "$tmp/sig.ossl" "$3" 2>"$tmp/err" ||
		{ no "openssl dgst -sign with $1 failed: $(cat "$tmp/err")"; return; }
	"$mote" crypto verify --key "$2" "$tmp/sig.ossl" "$3" >/dev/null 2>"$tmp/err" ||
		no "mote does not verify openssl's signature by $1: $(cat "$tmp/err")"
	# and neither takes the other's signature for another file
	"$mote" crypto verify --key "$2" "$tmp/sig.ossl" "$1" >/dev/null 2>&1 &&
		no "mote verifies openssl's signature over another file"
	# shellcheck disable=SC2086
	"$ossl" dgst -sha256 $pss -verify "$2" -signature "$tmp/sig.mote" "$1" >/dev/null 2>&1 &&
		no "openssl verifies mote's signature over another file"
	return 0
}

# the hex modulus of a key as mote prints it, upper case on one line
mote_n() {
	"$mote" crypto key "$1" | awk '/^  n /{f = 1; next} /^  e /{f = 0} f { printf "%s", $1 }' |
		tr 'a-f' 'A-F'
}

cd "$here" || exit 2
msg=$root/AGENTS.md
both_ways test3072.pem test3072.pub.pem "$msg"
both_ways test3072.pk8.pem test3072.pub.pem "$msg"
"$ossl" rsa -in test2048.pem -pubout -out "$tmp/pub2048.pem" 2>/dev/null
both_ways test2048.pem "$tmp/pub2048.pem" "$msg"

[ "$(mote_n test3072.pem)" = "$("$ossl" rsa -in test3072.pem -noout -modulus 2>/dev/null | sed 's/^Modulus=//')" ] ||
	no "the modulus mote reads from test3072.pem is not openssl's"

# The block's signature, as Espressif's documentation verifies one:
# the 384 bytes at offset 812, little-endian, reversed into a file.
"$mote" crypto block --key test3072.pem -o "$tmp/block" "$msg" >/dev/null 2>&1 || no "mote crypto block failed"
dd if="$tmp/block" bs=1 skip=812 count=384 2>/dev/null | od -An -v -tu1 | tr -s ' \n' '\n\n' | sed '/^$/d' |
	awk '{ a[NR] = $1 } END { for (i = NR; i > 0; i--) printf "%c", a[i] + 0 }' >"$tmp/sig.block"
[ "$(wc -c <"$tmp/sig.block" | tr -d ' ')" = 384 ] || no "the block's signature did not reverse into 384 bytes"
"$ossl" dgst -sha256 -binary "$msg" >"$tmp/digest"
dd if="$tmp/block" bs=1 skip=4 count=32 2>/dev/null | cmp -s - "$tmp/digest" ||
	no "the block's digest is not openssl's SHA-256 of the image"
"$ossl" pkeyutl -verify -in "$tmp/digest" -pubin -inkey test3072.pub.pem -sigfile "$tmp/sig.block" \
	-pkeyopt rsa_padding_mode:pss -pkeyopt rsa_pss_saltlen:32 -pkeyopt digest:sha256 >"$tmp/out" 2>&1 ||
	no "openssl pkeyutl does not verify the block's signature: $(cat "$tmp/out")"

# Keys made now.
for bits in 2048 3072 4096; do
	"$ossl" genrsa -out "$tmp/k$bits.pem" "$bits" 2>/dev/null || { no "openssl genrsa $bits failed"; continue; }
	"$ossl" rsa -in "$tmp/k$bits.pem" -pubout -out "$tmp/p$bits.pem" 2>/dev/null
	"$ossl" pkcs8 -topk8 -nocrypt -in "$tmp/k$bits.pem" -out "$tmp/k$bits.pk8.pem" 2>/dev/null
	both_ways "$tmp/k$bits.pem" "$tmp/p$bits.pem" "$msg"
	both_ways "$tmp/k$bits.pk8.pem" "$tmp/p$bits.pem" "$msg"
	[ "$(mote_n "$tmp/k$bits.pem")" = "$("$ossl" rsa -in "$tmp/k$bits.pem" -noout -modulus 2>/dev/null | sed 's/^Modulus=//')" ] ||
		no "the modulus mote reads from a new $bits-bit key is not openssl's"
done

[ "$fail" -eq 0 ] && echo "crypto/openssl.sh: ok ($("$ossl" version))"
exit "$fail"
