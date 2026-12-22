#!/bin/sh
# std.tls on the hosts (docs/tls.md §9, §10):
#
#  1. test/tls/vectors (the public-key primitives against RFC 7748, RFC
#     8032, RFC 6979, RFC 8448 and Wycheproof) and test/tls/pipe (server
#     and client over std.test.pipe.wire) through `gyr test --host HOST`
#     on each host that runs here: macos-aarch64 natively on an Apple
#     silicon Mac, linux-aarch64 natively or in GYR_CONTAINER,
#     linux-x86_64 natively; a host that can run neither way is skipped
#     with a line;
#  2. test/tls/mkcred on the machine's own host: the committed credentials
#     files made again from test/tls/certs' DER, byte for byte;
#  3. the HTTPS gate on the machine's own host: test/tls/https (the Phase 3
#     web server with tls) serving two connections to curl (CURL, default
#     curl; a test-only tool), /temp and / on one kept alive, then / with
#     Connection: close, the bodies checked and TLS 1.3 with
#     CHACHA20-POLY1305 seen in curl's report; skipped without curl;
#  4. TLS 1.2 and 1.3 in both directions, including mutual TLS,
#     Gyr-issued certificates, and test/tls/client against `openssl s_server`
#     with the P-256, the Ed25519 and the CA's certificates, and refusing a
#     certificate it does not trust (OPENSSL, else an openssl that is
#     OpenSSL 3 or later; skipped without one);
#  5. the record layer's fuzz for FUZZ_SECS seconds (default 5;
#     test/tls/fuzz.sh, docs/tls.md §9.4).
#  6. the RAM per connection: the ESP32-C3's (test/tls/c3, at most 24 KB)
#     and the machine's host's (test/tls/https), and server and client
#     over the pipe on the simulated ESP32-C3 (test/tls/c3pipe, its cycles).
#
# usage: sh test/tls/run.sh GYR ROOT
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/tls
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-tls.XXXXXX")
server=
trap '[ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
bad() {
	echo "FAIL $*"
	fail=1
}

# ---- 1. the vectors and the pipe, on each host that runs here
for h in macos-aarch64 linux-aarch64 linux-x86_64; do
	container=${GYR_CONTAINER:-}
	[ "$h" = linux-x86_64 ] && container=${GYR_CONTAINER_AMD64:-}
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "$container" ]; }; then
		echo "tls: $h skipped: not this machine's host, and no container runs it"
		continue
	fi
	for t in vectors/vectors.gyr pipe/pipe.gyr; do
		(cd "$here/${t%/*}" && bounded 900 env GYR_CONTAINER="$container" "$gyr" test --host "$h" --until 600s "${t#*/}") >"$tmp/out" 2>&1
		if [ $? -ne 0 ] || ! grep -q '^result .* 0 failed$' "$tmp/out"; then
			bad "test/tls/$t on $h"
			grep -v '^ok\|warning: the instance\|^ \|^$' "$tmp/out" | head -20
		else
			echo "tls: $t on $h: $(sed -n 's/^result *//p' "$tmp/out")"
		fi
	done
done

[ -n "$native" ] || {
	echo "tls: the credentials, the HTTPS gate and the client skipped: this machine is no host"
	exit $fail
}

# ---- 2. the credentials files, made again
credfail=0
for c in "p256 p256" "ed25519 ed25519" "leaf leaf ca"; do
	set -- $c
	name=$1
	shift
	certs=
	for k in "$@"; do certs="$certs $here/certs/$k.der"; done
	# shellcheck disable=SC2086
	(cd "$here/mkcred" && bounded 300 "$gyr" run --host "$native" mkcred.gyr -- \
		"$here/certs/$name.key.der" "$tmp/$name.cred" $certs) >"$tmp/out" 2>&1
	if [ $? -ne 0 ] || ! cmp -s "$tmp/$name.cred" "$here/certs/$name.cred"; then
		bad "test/tls/mkcred: certs/$name.cred is not made again byte for byte"
		credfail=1
		grep -v 'warning: the instance\|^ \|^$' "$tmp/out" | head -10
	fi
done
[ $credfail = 1 ] || echo "tls: mkcred makes test/tls/certs' three credentials files again, byte for byte"

# ---- 3. the HTTPS gate
curl=${CURL:-curl}
if ! command -v "$curl" >/dev/null 2>&1; then
	echo "tls: the HTTPS gate skipped: no curl"
else
	(cd "$here/https" && bounded 300 "$gyr" build --host "$native" https.gyr -o "$tmp/https") >"$tmp/out" 2>&1 ||
		{ bad "test/tls/https does not build"; grep -v 'warning: the instance\|^ \|^$' "$tmp/out" | head; }
	"$tmp/https" 2 >"$tmp/https.out" 2>&1 &
	server=$!
	n=0
	while ! grep -q '^port ' "$tmp/https.out" 2>/dev/null && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 's/^port //p' "$tmp/https.out")
	url=https://localhost:$port
	bounded 30 "$curl" -sS -v -4 --max-time 20 --cacert "$here/certs/p256.pem" "$url/temp" "$url/" \
		>"$tmp/body1" 2>"$tmp/curl1"
	c1=$?
	bounded 30 "$curl" -sS -v -4 --max-time 20 --cacert "$here/certs/p256.pem" -H 'Connection: close' "$url/" \
		>"$tmp/body2" 2>"$tmp/curl2"
	c2=$?
	reap "$server" 30
	sc=$?
	server=
	printf '{"seq": 7, "c": 21.500}' >"$tmp/want1"
	cat "$root/test/http/gate/index.html" >>"$tmp/want1"
	if [ $c1 -ne 0 ] || [ $c2 -ne 0 ] || [ $sc -ne 0 ]; then
		bad "the HTTPS gate: curl $c1, $c2, the server $sc"
		cat "$tmp/https.out" "$tmp/curl1" "$tmp/curl2" | tail -30
	elif ! cmp -s "$tmp/body1" "$tmp/want1" || ! cmp -s "$tmp/body2" "$root/test/http/gate/index.html"; then
		bad "the HTTPS gate: the bodies are not /temp's and the page"
	elif ! grep -q 'TLSv1.3 / .*CHACHA20.POLY1305' "$tmp/curl1"; then
		bad "the HTTPS gate: curl's report has no TLS 1.3 with CHACHA20-POLY1305"
		cat "$tmp/curl1"
	elif ! grep -qi 'verify ok\|certificate verified' "$tmp/curl1"; then
		bad "the HTTPS gate: curl's report has no verified certificate"
		cat "$tmp/curl1"
	elif ! grep -q 'Re-\{0,1\}using existing' "$tmp/curl1"; then
		# curl before 8.15 writes Re-using, later Reusing
		bad "the HTTPS gate: curl's report has no reuse of the first connection"
		cat "$tmp/curl1"
	else
		echo "tls: the HTTPS gate on $native: $($curl -V | head -1 | cut -d' ' -f1-2,4-5) got /temp and / over one TLS 1.3 connection ($(sed -n 's/.*SSL connection using //p' "$tmp/curl1" | head -1)), then / over another; $(sed -n 's/^served //p' "$tmp/https.out") served, $(sed -n 's/^failed //p' "$tmp/https.out") failed"
	fi
fi

# ---- 4. the client against openssl s_server
openssl=${OPENSSL:-}
if [ -z "$openssl" ]; then
	for o in openssl /opt/homebrew/bin/openssl /usr/local/bin/openssl; do
		if command -v "$o" >/dev/null 2>&1 && "$o" version 2>/dev/null | grep -q '^OpenSSL [3-9]'; then
			openssl=$o
			break
		fi
	done
fi
if [ -z "$openssl" ]; then
	echo "tls: the client against openssl s_server skipped: no OpenSSL 3 or later"
else
	(cd "$here/client" && bounded 300 "$gyr" build --host "$native" client.gyr -o "$tmp/client") >"$tmp/out" 2>&1 ||
		{ bad "test/tls/client does not build"; grep -v 'warning: the instance\|^ \|^$' "$tmp/out" | head; }
	c=$here/certs
	"$openssl" req -x509 -newkey rsa:2048 -nodes -subj /CN=Issuer -days 2 -sha256 \
		-addext basicConstraints=critical,CA:TRUE -keyout "$tmp/ca.key" -out "$tmp/ca.pem" >"$tmp/keylog" 2>&1 &&
	# Same issuer name, different signing key. The signature must fail.
	"$openssl" req -x509 -newkey rsa:2048 -nodes -subj /CN=Issuer -days 2 -sha256 \
		-addext basicConstraints=critical,CA:TRUE -keyout "$tmp/other.key" -out "$tmp/other.pem" >>"$tmp/keylog" 2>&1 &&
	"$openssl" req -new -newkey rsa:2048 -nodes -subj /CN=localhost -keyout "$tmp/rsa.key" -out "$tmp/leaf.csr" >>"$tmp/keylog" 2>&1 &&
	printf 'subjectAltName=DNS:localhost\n' >"$tmp/ext" &&
	"$openssl" x509 -req -in "$tmp/leaf.csr" -CA "$tmp/ca.pem" -CAkey "$tmp/ca.key" -set_serial 2 -days 1 -sha256 \
		-extfile "$tmp/ext" -outform DER -out "$tmp/rsa.der" 2>>"$tmp/keylog" &&
	"$openssl" pkey -in "$tmp/rsa.key" -outform DER -out "$tmp/rsa.key.der" || bad "creating temporary RSA chain"
	# The same leaf signed with SHA-384 and SHA-512.
	for bits in 384 512; do
		"$openssl" x509 -req -in "$tmp/leaf.csr" -CA "$tmp/ca.pem" -CAkey "$tmp/ca.key" -set_serial 3 -days 1 "-sha$bits" \
			-extfile "$tmp/ext" -outform DER -out "$tmp/rsa$bits.der" 2>>"$tmp/keylog" &&
		cp "$tmp/rsa.key.der" "$tmp/rsa$bits.key.der" || bad "creating temporary RSA/SHA-$bits chain"
	done
	# RSA private operations without the TLS feature. OpenSSL reads the SPKI and
	# encrypts messages with fresh PKCS#1 v1.5 padding.
	(cd "$here/rsa" && bounded 300 "$gyr" build --host "$native" rsa_openssl.gyr -o "$tmp/rsa_openssl") >"$tmp/rsa_openssl.log" 2>&1 &&
	"$openssl" pkey -in "$tmp/rsa.key" -pubout -outform DER -out "$tmp/signer.der" &&
	"$openssl" genrsa -out "$tmp/short.key" 1024 >>"$tmp/keylog" 2>&1 &&
	"$openssl" rsa -in "$tmp/short.key" -RSAPublicKey_out -outform DER -out "$tmp/short.der" 2>>"$tmp/keylog" &&
	printf document | "$openssl" dgst -sha256 -sign "$tmp/short.key" -out "$tmp/short.sig" &&
	printf document | "$openssl" dgst -sha256 -sign "$tmp/rsa.key" -out "$tmp/sha256.sig" &&
	printf document | "$openssl" dgst -sha1 -sign "$tmp/rsa.key" -out "$tmp/signature" &&
	(cd "$tmp" && bounded 60 ./rsa_openssl "$openssl") ||
		{ bad "RSA interoperability"; head "$tmp/rsa_openssl.log"; }
	"$openssl" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:secp384r1 -nodes -subj /CN=localhost -days 2 -sha384 \
		-addext subjectAltName=DNS:localhost -keyout "$tmp/ec.key" -out "$tmp/p384.pem" >>"$tmp/keylog" 2>&1 &&
	"$openssl" x509 -in "$tmp/p384.pem" -outform DER -out "$tmp/p384.der" &&
	"$openssl" pkey -in "$tmp/ec.key" -outform DER -out "$tmp/p384.key.der" || bad "creating temporary P-384 certificate"
	# Reverse roles. The Gyr server issues a client certificate and
	# authenticates s_client. Exercise PKCS#1 and PKCS#8 RSA keys.
	(cd "$here/mutual" && bounded 300 "$gyr" build --host "$native" mutual.gyr -o "$tmp/mutual") >"$tmp/build" 2>&1 ||
		{ bad "mutual TLS server build"; head "$tmp/build"; }
	"$openssl" pkcs8 -topk8 -nocrypt -in "$tmp/rsa.key" -outform DER -out "$tmp/rsa.pk8" || bad "encoding PKCS#8"
	(cd "$tmp" && exec ./mutual) >"$tmp/mutual.log" 2>&1 &
	server=$!
	n=0
	while ! grep -q '^port ' "$tmp/mutual.log" && kill -0 "$server" 2>/dev/null && [ "$n" -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 's/^port //p' "$tmp/mutual.log")
	if [ -n "$port" ]; then
		"$openssl" verify -x509_strict -CAfile "$tmp/root.pem" -purpose sslserver -verify_ip 127.0.0.1 "$tmp/client.pem" &&
		"$openssl" verify -x509_strict -CAfile "$tmp/root.pem" -purpose sslclient -verify_hostname worker.local "$tmp/client.pem" ||
			bad "verifying Gyr-issued certificates"
		for version in -tls1_3 -tls1_2; do
			printf ping | bounded 20 "$openssl" s_client -connect "127.0.0.1:$port" "$version" -quiet -alpn http/1.1 \
				-verify_return_error -CAfile "$tmp/ca.pem" -verify_hostname localhost -cert "$tmp/client.pem" \
				-key "$tmp/client.key" >"$tmp/reply" 2>"$tmp/errors" &&
				grep -q '^pong$' "$tmp/reply" ||
				{ bad "mutual TLS $version with RSA server"; cat "$tmp/errors" "$tmp/mutual.log"; }
		done
		if bounded 20 "$openssl" s_client -connect "127.0.0.1:$port" -tls1_2 -quiet \
			-verify_return_error -CAfile "$tmp/ca.pem" -verify_hostname localhost </dev/null >"$tmp/reply" 2>"$tmp/errors"; then
			bad "TLS 1.2 accepted a missing client certificate"
		fi
	else
		bad "mutual TLS server did not start"
	fi
	reap "$server" 10 || { bad "mutual TLS server"; cat "$tmp/mutual.log"; }
	server=
	for run in "p256 p256 - ok -tls1_2" "p256 ecdh - ok -tls1_2" "p256 p256 - ok" "p256 ecdh - ok" \
		"ed25519 ed25519 - ok" "leaf ca ca.pem ok" "leaf p256 - refused" \
		"rsa rsa - ok -tls1_2 mutual" "rsa rsa - ok -tls1_3 mutual" "rsa rsa - ok -tls1_2" \
		"rsa rsa - ok" "rsa rsa other.pem refused" "rsa rsa other.pem refused -tls1_2" "p384 p384 - ok" \
		"rsa384 rsa - ok" "rsa512 rsa - ok" "rsa384 rsa other.pem refused" "rsa512 rsa other.pem refused"; do
		set -- $run
		chain=
		[ "$3" = - ] || chain="-cert_chain $c/$3"
		[ "$2" != ecdh ] || chain="-groups P-256"
		root_file=$tmp/ca.pem
		case $1 in
		rsa* | p384)
			[ "$1" = p384 ] && root_file=$tmp/p384.pem
			[ "$3" = other.pem ] && root_file=$tmp/other.pem
			c=$tmp
			chain="-ciphersuites TLS_AES_128_GCM_SHA256 -alpn http/1.1"
			;;
		esac
		client_key=
		client_cert=
		if [ "${6:-}" = mutual ]; then
			client_key=$tmp/client.key.der
			client_cert=$tmp/client.der
			chain="$chain -Verify 1 -verify_return_error"
			ca_file=$tmp/root.pem
		else
			ca_file=$tmp/ca.pem
		fi
		# Let the kernel reserve a free port, even during parallel runs.
		# Without -quiet, s_server reports the bound address once ready.
		: >"$tmp/ss"
		# shellcheck disable=SC2086
		"$openssl" s_server -CAfile "$ca_file" -accept 127.0.0.1:0 -cert "$c/$1.der" -certform DER -key "$c/$1.key.der" -keyform DER \
			$chain "${5:--tls1_3}" -www -naccept 1 >"$tmp/ss" 2>&1 &
		server=$!
		n=0
		while ! grep -q '^ACCEPT ' "$tmp/ss" && kill -0 "$server" 2>/dev/null && [ "$n" -lt 100 ]; do
			sleep 0.1
			n=$((n + 1))
		done
		port=$(sed -n 's/^ACCEPT 127[.]0[.]0[.]1:\([1-9][0-9]*\)$/\1/p' "$tmp/ss")
		if [ -z "$port" ]; then
			bad "s_server did not report a bound loopback port for $1"
			head "$tmp/ss"
			kill "$server" 2>/dev/null
			reap "$server" 10 >/dev/null 2>&1
			server=
			continue
		fi
		bounded 60 "$tmp/client" "$port" "$2" "$root_file" "$client_key" "$client_cert" >"$tmp/cl" 2>&1
		rc=$?
		if [ "$4" = refused ] || [ "$rc" -ne 0 ]; then kill "$server" 2>/dev/null; fi
		reap "$server" 10 >/dev/null 2>&1
		server=
		if [ "$4" = ok ]; then
			if [ $rc -ne 0 ] || ! grep -q '^HTTP/1.0 200 ok$' "$tmp/cl" || ! grep -q 'then close_notify' "$tmp/cl"; then
				bad "the client against s_server with $1 (trusting $2)"
				cat "$tmp/cl" "$tmp/ss" | head -20
			fi
		elif [ $rc -eq 0 ] || ! grep -q 'handshake failed: Certificate' "$tmp/cl"; then
			bad "the client trusted s_server's $1 under $2's certificate"
			cat "$tmp/cl" | head
		fi
	done
	echo "tls: the client against $("$openssl" version | cut -d' ' -f1-2) s_server: TLS 1.2 and 1.3, P-256, Ed25519, P-384, RSA, ALPN and client authentication"
fi

# ---- 5. the record layer's fuzz
FUZZ_SECS=${FUZZ_SECS:-5} sh "$here/fuzz.sh" "$gyr" "$root" || bad "test/tls/fuzz.sh"

# ---- 6. the RAM per connection: the C3's within 24 KB, the host's exact
(cd "$here/c3" && bounded 300 "$gyr" size https.gyr) >"$tmp/c3" 2>&1
per=$(sed -n 's/^tls  *ram [0-9]* bytes: [0-9]* connections* x \([0-9]*\)$/\1/p' "$tmp/c3")
if [ -z "$per" ] || [ "$per" -gt 24576 ]; then
	bad "test/tls/c3: no tls line, or above 24 KB per connection: ${per:-none}"
	grep -v 'warning: the instance\|^ \|^$' "$tmp/c3" | head
else
	echo "tls: the ESP32-C3's RAM per TLS connection $per bytes (<= 24576): $(sed -n 's/^tls  *//p' "$tmp/c3")"
fi
# (some minutes of simulation in the release build; DEBUG=1's sanitizers,
# beside a CI part's other simulator groups, can take it past 10)
c3s=600
[ "${DEBUG:-0}" = 1 ] && c3s=1800
(cd "$here/c3pipe" && bounded $c3s "$gyr" test --until 20s pipe.gyr) >"$tmp/c3pipe" 2>&1
if [ $? -ne 0 ] || ! grep -q '^result .* 0 failed$' "$tmp/c3pipe"; then
	bad "test/tls/c3pipe: the handshake over the pipe on the simulated ESP32-C3"
	grep -v 'warning: the instance\|^ \|^$' "$tmp/c3pipe" | head
else
	echo "tls: server and client over the pipe on the simulated ESP32-C3: $(sed -n 's/^ok  *p256_self_signed  *//p' "$tmp/c3pipe") for both handshakes and the exchange"
fi
(cd "$here/https" && bounded 300 "$gyr" size --host "$native" https.gyr) >"$tmp/host" 2>&1
line=$(sed -n 's/^tls ram //p' "$tmp/host")
[ -n "$line" ] || bad "test/tls/https: no tls line in gyr size --host $native"
echo "tls: $native's RAM per TLS connection: $line"

exit $fail
