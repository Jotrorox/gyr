#!/bin/sh
# mote crypto beyond its golden cases (docs/crypto.md §8, §9): what needs
# more than one file. The key dump of the test key in its three forms; a
# signature written and verified, and refused over another file; a
# signature block written, read back alone and at the end of an image, two
# blocks in a sector, an image changed under its block; the refusals.
# Everything is built in a temporary directory.
#
# usage: test/crypto/run.sh MOTE ROOT      (UPDATE=1 rewrites test/crypto/expected/)

set -u
export LC_ALL=C
mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
root=$(cd "$root" && pwd -P) || exit 2
here=$root/test/crypto
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-crypto.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "crypto/run.sh: $*"
	fail=1
}
# same NAME: $tmp/out is test/crypto/expected/NAME (or becomes it, UPDATE=1)
same() {
	if [ "${UPDATE:-}" = 1 ]; then
		mkdir -p "$here/expected"
		cmp -s "$tmp/out" "$here/expected/$1" || { cp "$tmp/out" "$here/expected/$1"; echo "UPDATED $1"; }
	elif ! diff "$here/expected/$1" "$tmp/out" >"$tmp/diff" 2>&1; then
		no "$1 differs from test/crypto/expected/$1"
		sed 's/^/    /' "$tmp/diff"
	fi
}
# refuses CODE TEXT CMD...: CMD exits CODE with TEXT on stderr
refuses() {
	want=$1 text=$2
	shift 2
	"$@" >"$tmp/out" 2>"$tmp/err"
	code=$?
	[ "$code" -eq "$want" ] || no "$*: exit $code, not $want"
	grep -q -- "$text" "$tmp/err" || { no "$*: no '$text' in"; sed 's/^/    /' "$tmp/err"; }
}

cd "$here" || exit 2
key=test3072.pem
salt=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f

# The key dump: the same public key from the PKCS#1, the PKCS#8 and the
# public form; never a private value.
"$mote" crypto key $key >"$tmp/out" 2>&1 || no "crypto key $key failed"
same key.txt
for k in test3072.pk8.pem test3072.pub.pem; do
	"$mote" crypto key $k 2>&1 | sed 1d >"$tmp/k2"
	sed 1d "$tmp/out" | cmp -s - "$tmp/k2" || no "crypto key $k: not the key of $key"
done
"$mote" crypto key test2048.pem >"$tmp/out" 2>&1 || no "crypto key test2048.pem failed"
same key2048.txt

# FIPS 180-4's "abc", from a file; several files, one unreadable.
printf abc >"$tmp/abc"
"$mote" crypto sha256 "$tmp/abc" | grep -q '^ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  ' ||
	no "crypto sha256 of abc"
: >"$tmp/empty"
"$mote" crypto sha256 "$tmp/empty" | grep -q '^e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  ' ||
	no "crypto sha256 of nothing"
if command -v shasum >/dev/null 2>&1; then
	[ "$("$mote" crypto sha256 "$root/AGENTS.md" | cut -c1-64)" = "$(shasum -a 256 "$root/AGENTS.md" | cut -c1-64)" ] ||
		no "crypto sha256 AGENTS.md is not shasum's"
fi
refuses 2 "cannot read '$tmp/none'" "$mote" crypto sha256 "$tmp/abc" "$tmp/none"
grep -q '^ba7816bf' "$tmp/out" || no "crypto sha256: the readable file's line is missing"
refuses 2 "usage: mote crypto" "$mote" crypto sha256
refuses 2 "usage: mote crypto" "$mote" crypto

# An image of two sectors; its signature, written and verified.
awk 'BEGIN { for (i = 0; i < 8192; i++) printf "%c", 65 + i % 26 }' >"$tmp/image"
"$mote" crypto sign --key $key --salt $salt -o "$tmp/sig" "$tmp/image" >"$tmp/out" 2>&1 ||
	no "crypto sign -o failed"
[ "$(wc -c <"$tmp/sig" | tr -d ' ')" = 384 ] || no "the signature is not 384 bytes"
"$mote" crypto verify --key $key "$tmp/sig" "$tmp/image" >"$tmp/out" 2>&1 || no "crypto verify (private key) failed"
"$mote" crypto verify --key test3072.pub.pem "$tmp/sig" "$tmp/image" >"$tmp/out" 2>&1 ||
	no "crypto verify (public key) failed"
grep -q 'signature ok (RSASSA-PSS, SHA-256, salt 32, 3072-bit key)' "$tmp/out" || no "crypto verify's line"
# a random salt: another signature of the same file, as valid
"$mote" crypto sign --key $key -o "$tmp/sig2" "$tmp/image" >/dev/null 2>&1 || no "crypto sign (random salt) failed"
cmp -s "$tmp/sig" "$tmp/sig2" && no "two salts gave one signature"
"$mote" crypto verify --key $key "$tmp/sig2" "$tmp/image" >/dev/null 2>&1 || no "crypto verify (random salt) failed"
"$mote" crypto sign --key $key "$tmp/image" 2>&1 | grep -q '^salt = [0-9a-f]\{64\}$' || no "crypto sign prints no salt"
refuses 1 "is not the RSASSA-PSS signature" "$mote" crypto verify --key $key "$tmp/sig" "$tmp/abc"
refuses 1 "is not the RSASSA-PSS signature" "$mote" crypto verify --key $key "$tmp/abc" "$tmp/image"
refuses 1 "is not the RSASSA-PSS signature" "$mote" crypto verify --key $key "$tmp/image" "$tmp/image"
refuses 1 "is not the RSASSA-PSS signature" "$mote" crypto verify --key test2048.pem "$tmp/sig" "$tmp/image"
refuses 2 "cannot read" "$mote" crypto verify --key $key "$tmp/none" "$tmp/image"
refuses 2 "cannot read" "$mote" crypto verify --key $key "$tmp/sig" "$tmp/none"
refuses 2 "usage: mote crypto" "$mote" crypto verify --key $key "$tmp/sig"
refuses 2 "cannot read" "$mote" crypto sign --key $key "$tmp/none"
refuses 2 "cannot read" "$mote" crypto sign --key "$tmp/none" "$tmp/image"
refuses 2 "cannot write" "$mote" crypto sign --key $key -o "$tmp/no/dir/sig" "$tmp/image"
refuses 2 "usage: mote crypto" "$mote" crypto sign --key $key
refuses 2 "hex digits" "$mote" crypto sign --key $key --salt "${salt%f}g" "$tmp/image"
refuses 2 "usage: mote crypto" "$mote" crypto key
refuses 2 "missing argument" "$mote" crypto sign --key

# Keys that are none.
refuses 1 "no PEM block" "$mote" crypto key "$tmp/abc"
awk 'BEGIN { for (i = 0; i < 17000; i++) printf "A" }' >"$tmp/long.pem"
refuses 1 "longer than CRYPTO_KEY_MAX (16384 bytes)" "$mote" crypto key "$tmp/long.pem"
{ echo "-----BEGIN RSA PRIVATE KEY-----"; echo "Proc-Type: 4,ENCRYPTED"; echo; echo AAAA
  echo "-----END RSA PRIVATE KEY-----"; } >"$tmp/enc.pem"
refuses 1 "encrypted" "$mote" crypto sign --key "$tmp/enc.pem" "$tmp/image"
refuses 1 "encrypted" "$mote" crypto block --key "$tmp/enc.pem" "$tmp/image"

# The signature block: written, read back alone.
"$mote" crypto block --key $key --salt $salt -o "$tmp/block" "$tmp/image" >"$tmp/out" 2>&1 ||
	no "crypto block -o failed"
[ "$(wc -c <"$tmp/block" | tr -d ' ')" = 1216 ] || no "the block is not 1216 bytes"
"$mote" crypto dump-block "$tmp/block" >"$tmp/out" 2>&1 || no "crypto dump-block BLOCK failed"
same block.txt
# and what crypto block prints without -o is that dump under its own first line
"$mote" crypto block --key $key --salt $salt "$tmp/image" 2>&1 | sed -e 1d -e '$d' >"$tmp/b1"
sed -e 1d -e '$d' "$tmp/out" | cmp -s - "$tmp/b1" || no "crypto block and dump-block print two dumps"

# The image with its signature sector: the block, then erased flash.
awk 'BEGIN { for (i = 0; i < 4096 - 1216; i++) printf "%c", 255 }' >"$tmp/ff"
cat "$tmp/image" "$tmp/block" "$tmp/ff" >"$tmp/signed"
[ "$(wc -c <"$tmp/signed" | tr -d ' ')" = 12288 ] || no "the signed image is not 12288 bytes (awk's %c?)"
"$mote" crypto dump-block "$tmp/signed" >"$tmp/out" 2>&1 || { no "crypto dump-block IMAGE failed"; cat "$tmp/out"; }
sed "s,$tmp/,," "$tmp/out" >"$tmp/out2" && mv "$tmp/out2" "$tmp/out"
same signed.txt
# two blocks in the sector (a second signature, another salt)
"$mote" crypto block --key $key -o "$tmp/block2" "$tmp/image" >/dev/null 2>&1 || no "crypto block (random salt) failed"
awk 'BEGIN { for (i = 0; i < 4096 - 2432; i++) printf "%c", 255 }' >"$tmp/ff2"
cat "$tmp/image" "$tmp/block" "$tmp/block2" "$tmp/ff2" >"$tmp/signed2"
"$mote" crypto dump-block "$tmp/signed2" >"$tmp/out" 2>&1 || no "crypto dump-block with two blocks failed"
[ "$(grep -c '^signature block [01]:$' "$tmp/out")" = 2 ] || no "two blocks were not both dumped"
[ "$(grep -c "verified: R, M', the image's digest, the signature" "$tmp/out")" = 2 ] || no "two blocks were not both verified"
# the sector alone: the blocks, no image to compare with
cat "$tmp/block" "$tmp/ff" >"$tmp/sector"
"$mote" crypto dump-block "$tmp/sector" 2>&1 | grep -q "verified: R, M', the signature" || no "crypto dump-block SECTOR failed"

# The refusals: the image changed under its block, a block changed, an
# erased sector, a file of no such size.
awk 'BEGIN { for (i = 0; i < 8192; i++) printf "%c", 66 + i % 25 }' >"$tmp/other"
cat "$tmp/other" "$tmp/block" "$tmp/ff" >"$tmp/forged"
refuses 1 "digest is not the image's" "$mote" crypto dump-block "$tmp/forged"
{ printf 'x'; tail -c +2 "$tmp/block"; } >"$tmp/bad"
refuses 1 "first byte is 0x78, not 0xE7" "$mote" crypto dump-block "$tmp/bad"
{ head -c 600 "$tmp/block"; printf 'x'; tail -c +602 "$tmp/block"; } >"$tmp/bad"
refuses 1 "CRC32" "$mote" crypto dump-block "$tmp/bad"
cat "$tmp/ff" "$tmp/ff" >"$tmp/erased"
head -c 4096 "$tmp/erased" >"$tmp/sector"
refuses 1 "no signature block (the sector is erased)" "$mote" crypto dump-block "$tmp/sector"
refuses 1 "has 3 bytes: neither a signature block (1216) nor" "$mote" crypto dump-block "$tmp/abc"
refuses 2 "cannot read" "$mote" crypto dump-block "$tmp/none"
refuses 2 "usage: mote crypto" "$mote" crypto dump-block
refuses 2 "usage: mote crypto" "$mote" crypto block --key $key
refuses 2 "cannot read" "$mote" crypto block --key $key "$tmp/none"
refuses 2 "cannot write" "$mote" crypto block --key $key -o "$tmp/no/dir/b" "$tmp/image"

[ "$fail" -eq 0 ] && echo "crypto/run.sh: ok"
exit "$fail"
