#!/bin/sh
# Makes test/tls/certs/: the test keys and certificates of std.tls's tests
# and of the HTTPS gate (docs/tls.md §9), with OpenSSL 3 or later
# (OPENSSL, default openssl). Run once; the files are committed and the
# suite never runs this. Every key here is a test key, public, for
# nothing but these tests.
#
#   p256.key.der, p256.der, p256.pem   P-256, self-signed: localhost,
#                                      mote.local, 127.0.0.1 (the gate's)
#   ed25519.key.der, ed25519.der       Ed25519, self-signed: mote.local
#   ca.key.der, ca.der                 P-256, a CA (cA, keyCertSign)
#   leaf.key.der, leaf.der             Ed25519, mote.local, signed by ca
#
# Valid from 2026 for 100 years.
#
# usage: OPENSSL=/opt/homebrew/bin/openssl sh test/tls/certs/gen.sh

set -eu
o=${OPENSSL:-openssl}
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
cd "$t"

cat >ext.cnf <<'EOF'
[ leaf ]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature
extendedKeyUsage = serverAuth
subjectAltName = DNS:localhost, DNS:mote.local, IP:127.0.0.1
[ edleaf ]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature
subjectAltName = DNS:mote.local
[ ca ]
basicConstraints = critical, CA:TRUE
keyUsage = critical, keyCertSign
EOF

key() { "$o" genpkey -algorithm "$1" ${2:+-pkeyopt "$2"} -outform DER -out "$here/$3.key.der"; }
key EC ec_paramgen_curve:P-256 p256
key ED25519 "" ed25519
key EC ec_paramgen_curve:P-256 ca
key ED25519 "" leaf

self() {
	"$o" req -new -x509 -key "$here/$1.key.der" -keyform DER -subj "/CN=$2" -days 36500 \
		-extensions "$3" -config ext.cnf -outform DER -out "$here/$1.der"
}
# req needs a [ req ] section; give it one
printf '[ req ]\ndistinguished_name = dn\n[ dn ]\n' >>ext.cnf
self p256 "mote test p256" leaf
self ed25519 "mote test ed25519" edleaf
self ca "mote test ca" ca
"$o" req -new -key "$here/leaf.key.der" -keyform DER -subj "/CN=mote test leaf" -config ext.cnf -out leaf.csr
"$o" x509 -req -in leaf.csr -CA "$here/ca.der" -CAform DER -CAkey "$here/ca.key.der" -CAkeyform DER \
	-days 36500 -extensions edleaf -extfile ext.cnf -set_serial 2 -outform DER -out "$here/leaf.der"
"$o" x509 -inform DER -in "$here/p256.der" -out "$here/p256.pem"
"$o" x509 -inform DER -in "$here/ed25519.der" -out "$here/ed25519.pem"
"$o" x509 -inform DER -in "$here/ca.der" -out "$here/ca.pem"
