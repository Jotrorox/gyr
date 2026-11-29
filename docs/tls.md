# std.tls — TLS 1.3 behind a feature

This file is the spec of Phase 4's task 88: the module `std/tls/` (`use
std.tls` or `use tls`), its memory `std/tls/mem/` (`tls.mem`), the feature
flag that gates it (`[std] features` of gyr.toml, `modules_features` in
`src/modreq.c`, `toml_std_feature_table` and `ct_toml_features` in
`src/comptime_io.c`), `[memory] tls` (`toml_tls`, `ct_toml_tls`,
`modules_configure`), the `tls` line of `gyr size` (`print_tls` in
`src/thumb_out.c` and `src/a64_out.c`), `std.test.pipe.wire` (a duplex
stream in memory), os.sys's `random`, and the tests of `std/tls/tests/`
and `test/tls/`. The code follows this file; when they disagree, the code
is wrong or this file is changed first, in the same commit.

The plan (task 88): "std.tls, Tier 2 and up, behind `[std] features = {
net = ["tls"] }` so a build without it carries no bytes of it and a part's
gyr size shows its RAM per connection on its own line: TLS 1.3 only, one
cipher suite (TLS_CHACHA20_POLY1305_SHA256), X25519 key exchange, HKDF
over the Phase 3 Sha256, Ed25519 and ECDSA P-256 for server
authentication (the P-256 implementation is the one piece that is new,
since browsers do not accept Ed25519 certificates), an X.509 parser for
the certificate chain into views over the received bytes, server and
client roles, session resumption left out. Keys and certificates are
wire-layout structs loaded with from_bytes. Done: the Phase 3 HTTP server
with tls enabled serves https:// to a browser on the CI machine's curl (a
test-only tool) with a self-signed certificate; the handshake verified
against the RFC 8448 test vectors; a 60-second fuzz of the record layer;
gyr size showing ≤ 24 KB of RAM per TLS connection on the C3 and the
exact number on the host."

RFC numbers below are RFC 8446's sections unless they say otherwise.

## 1. The feature

`std.tls` is used only by a project that names it:

```toml
[std]
features = { net = ["tls"] }
```

`[std] features` takes two forms. The list, `features = ["net", "fs"]`
(docs/host.md §5), keeps each string as it is; the table, `features = {
net = ["tls"] }`, a module's features by the module's name, keeps each as
`MODULE.NAME` (`"net.tls"`). Both may name at most 16 entries of at most
31 bytes. A standard-library module behind a feature says so with a
top-level `pub const FEATURE: Str = "net.tls"` in one of its files (std.tls
in `tls.gyr`); before names are resolved, `modules_features` (src/modreq.c)
looks for it in every loaded module and, when gyr.toml does not name it,
gives one error at the `use` and resolves nothing:

    std.tls is behind a feature: name it in gyr.toml, [std] features = { net = ["tls"] } (docs/tls.md §1)

(`test/tls/feature/err_no_feature.gyr`). A build without the feature cannot
use the module, so it has none of its bytes; a build with it carries what
it reaches, as with any module (reachability, docs/passes.md). The
check is the part's or host's own: the feature is a fact of the project,
not of the target. Why "net": TLS rides on std.net's streams (and any
`std.stream.Stream`); doc.pdf's feature table groups it there.

`std.tls` is Tier 2 (`pub const REQUIRES: Str = "datastacks"`, docs/dma.md
§7): it waits on the full executor, and one record is 16 KB of RAM.

## 2. The module

```
pub async fn accept<T: Stream>(io: T, cred: &Credentials) -> Result<Conn<T>, Error>
pub async fn connect<T: Stream>(io: T, cfg: &ClientConfig) -> Result<Conn<T>, Error>
pub async fn read<T: Stream>(c: &mut Conn<T>, buf: &mut [u8]) -> Result<usize, stream.Error>
pub async fn write<T: Stream>(c: &mut Conn<T>, data: &[u8]) -> Result<(), stream.Error>
pub async fn shutdown<T: Stream>(c: &mut Conn<T>)
pub fn close<T: Stream>(c: Conn<T>)
pub fn alert<T: Stream>(c: &Conn<T>) -> u8
```

`accept` is the server's handshake on a stream it owns from then on,
`connect` the client's; each gives a `Conn<T>` or why not (`Error`), and
closes the stream when it fails, after a fatal alert where the protocol
has one (§5.6). A `Conn<T>` is a `std.stream.Stream` (docs/http.md §2):
`read`, `write` and `close` with it first, so std.http's reader and
writers take it unchanged (§10). `read` gives application data, `Ok(0)`
once the peer has sent close_notify, `Err(Reset)` for anything else that
ends it (an alert, a record that does not open, a stream that ends without
close_notify). `write` cuts data into records of `tls.mem.TX_PLAIN`
plaintext bytes. `shutdown` sends close_notify; `close` closes the stream
and gives the connection's slot back (§7). `close` is a plain function, as
the trait wants (an affine closer runs in a cancelled task's glue), so it
cannot send: call `shutdown` first when the peer should see a clean end.
`alert` is the alert that ended the connection, sent or received.

```
pub enum Error { Closed, Io, Alert, Protocol, Unsupported, Certificate,
                 Signature, Finished, Busy, TooLarge }
```

`Closed`: the peer closed the stream during the handshake; `Io`: the
stream failed; `Alert`: the peer sent a fatal alert; `Protocol`: the peer
broke the protocol (and was sent the alert that says how); `Unsupported`:
nothing in common (cipher suite, group, signature scheme, version);
`Certificate`: the server's chain is not vouched for or does not name the
host; `Signature`: CertificateVerify does not verify; `Finished`: a
Finished does not match; `Busy`: no slot (§7); `TooLarge`: a handshake
message longer than the receive buffer allows.

The primitives are public too, each tested against its standard (§9):
`chacha20_block`, `chacha20_xor`, `poly1305_*`, `aead_seal_in_place`,
`aead_open_in_place` (RFC 8439); `hmac_sha256`, `hmac_new/update/finish`,
`hkdf_extract`, `hkdf_expand`, `hkdf_expand_label`, `derive_secret`
(RFC 2104, RFC 5869, §7.1); `x25519`, `x25519_base` (RFC 7748);
`ed25519_public_key`, `ed25519_sign`, `ed25519_verify`, `sha512_of` (RFC
8032, FIPS 180-4); `p256_public_key`, `p256_sign`, `p256_verify_rs`,
`p256_verify_der`, `p256_sig_der`, `p256_ecdh` (FIPS 186-4, RFC 6979);
`x509_parse`, `x509_signed_by`, `x509_names`, `x509_anchored` (§6);
`key_from_der`, `credentials` (§3); and the key schedule's
`handshake_secret`, `master_secret`, `finished_data`, `th_new`,
`th_update`, `th_digest` (§4).

## 3. Keys and certificates

```
pub struct Key wire { pub kind: u8, pub secret: [u8; 32], pub public: [u8; 65] }
pub struct Credentials wire { pub key: Key, pub chain: [u8; ..CHAIN_MAX] }   // CHAIN_MAX = 4096
pub struct ClientConfig { pub host: &flash [u8], pub anchors: &flash [u8], pub verify: bool }
```

A server's key is `KEY_ED25519` (1: the seed in `secret`, the public key
in `public[0..32]`) or `KEY_P256` (2: the scalar, big endian, and the
uncompressed point). `Credentials` is the key and the certificate chain,
DER certificates one after another, the server's own first. Both are
wire structs (docs/bytes.md §2): a credentials file is a `Credentials`'s
bytes (`cred.to_bytes()`), and a program loads it with
`bytes.from_bytes<tls.Credentials>(&FILE)`, which checks the chain's
length against `CHAIN_MAX` and the rest by the walk. `test/tls/https/`
does so with a file read at compile time.

The file is made from what an OpenSSL-style tool writes:
`key_from_der(der)` reads PKCS#8's PrivateKeyInfo (RFC 5208, RFC 5958)
holding an Ed25519 key (RFC 8410 §7) or a P-256 one (id-ecPublicKey on
prime256v1), or SEC 1's ECPrivateKey (RFC 5915) alone, and works the public
half out (never taking a public key in the file on trust);
`credentials(key_der, chain)` makes the struct, the bytes after the
chain zeros (so that a file of it is the same each time it is made).
`test/tls/mkcred/` is a host program over them that writes a credentials
file (`gyr run --host H mkcred.gyr -- KEY.der OUT.bin CERT.der…`);
test/tls/run.sh makes `test/tls/certs/*.cred` again with it, byte for
byte. The file's layout is the struct's wire layout: the key's 98 bytes
(kind, secret, public), the chain's length (two bytes, little endian:
a capped array's length, docs/stacks.md §7), then CHAIN_MAX bytes.

A client's `ClientConfig` names the server (`host`: sent as server_name,
RFC 6066 §3, and looked for in the leaf's subjectAltName; empty: neither)
and the certificates it trusts (`anchors`, DER one after another), both in
flash (a string, a file read at compile time); `verify = false` skips the
chain (§6) but never the signature over the handshake.

## 4. The key schedule

`record.gyr`. The transcript hash (§4.4.1) is a running SHA-256 over every
handshake message sent or received, header included, in the connection's
state (`tls.mem.Hash`, std.crypto.sha256's `compress` over it):
`th_update` adds bytes, `th_digest` gives the hash so far and leaves the
running state as it was. The schedule (§7.1) without a PSK:

```
Early Secret     = HKDF-Extract(0, 0)
Handshake Secret = HKDF-Extract(Derive-Secret(Early, "derived", ""), ECDHE)
c/s hs traffic   = Derive-Secret(Handshake, "c hs traffic" | "s hs traffic", CH..SH)
Master Secret    = HKDF-Extract(Derive-Secret(Handshake, "derived", ""), 0)
c/s ap traffic   = Derive-Secret(Master, "c ap traffic" | "s ap traffic", CH..server Finished)
```

`handshake_secret(ecdhe)`, `master_secret(hs)`; a Finished's
verify_data is `finished_data(base_key, transcript_hash)` = HMAC(
HKDF-Expand-Label(base_key, "finished", "", 32), hash) (§4.4.4); a
direction's key and IV are HKDF-Expand-Label(secret, "key", "", 32) and
("iv", "", 12) (§7.3, `set_keys`), and a KeyUpdate's next secret
HKDF-Expand-Label(secret, "traffic upd", "", 32) (§7.2, `next_secret`).
HKDF is std.tls's HMAC over std.crypto.sha256's software (`digest_of`,
`compress`), which finishes before its first poll returns: the schedule is
plain functions. (The accelerated `hash()` is async and would make every
derivation an await; a TLS handshake hashes a few kilobytes.)

## 5. Records and the handshake

### 5.1 Records

`record.gyr`'s `seal` and `open` protect one record in place
(TLS_CHACHA20_POLY1305_SHA256, §5.2): the plaintext, then its content type,
then (no padding is added) the 16-byte tag; the header is
application_data, legacy version 3.3, the length; the AEAD's additional
data is the header; the nonce is the IV XOR the 64-bit sequence number,
big endian, in its last eight bytes (§5.3). `open` strips the zeros after
the content type; a tag that does not match, or nothing left but zeros, is
a failure (bad_record_mac). A record's ciphertext may be 2^14 + 256 bytes
(§5.2), its plaintext 2^14: a longer one is record_overflow, as a header
whose type is no TLS content type or whose version's major is not 3.

### 5.2 Reading

A record is read exactly: its five header bytes, then its length (the
stream is never asked for more, so nothing of the next record is held). A
handshake message may follow others in a record, or span records: the part
already read is moved to the front of the receive buffer and the next
record is read after it and opened there (`next_message`). A
ChangeCipherSpec (§5, D.4: one byte, 1) is passed over during the
handshake and is unexpected_message after it. An alert in the clear is
taken during the handshake (a peer that failed before its keys).

### 5.3 The server

`accept`: a ClientHello in one or more records, in the clear. It must
offer TLS 1.3 in supported_versions (else protocol_version), the null
compression only (else illegal_parameter), the cipher suite 0x1303, an
X25519 key share and the signature scheme of the server's key
(ecdsa_secp256r1_sha256, 0x0403, or ed25519, 0x0807); else
handshake_failure. No HelloRetryRequest is sent: a client that offers
X25519 without a share of it is refused, not asked again (every client of
§10 sends one; §11). PSKs, early data and the rest are not looked at.
Then, each into the transcript:

- ServerHello in the clear: the client's legacy_session_id echoed,
  0x1303, supported_versions 0x0304, the key share; and, when the client
  sent a session id, a ChangeCipherSpec (middlebox compatibility, D.4);
- with the handshake keys: EncryptedExtensions (empty), Certificate (the
  chain, no request context, no extensions per certificate),
  CertificateVerify (§4.4.3: the signature over 64 spaces, "TLS 1.3,
  server CertificateVerify", a zero and the transcript hash: Ed25519 over
  those 130 bytes, or ECDSA P-256 over their SHA-256 as DER), Finished;
  in records of `TX_PLAIN` bytes;
- the application keys for writing; then the client's Finished, checked
  in constant time (decrypt_error otherwise), and nothing after it in its
  record (unexpected_message); then the application keys for reading.

### 5.4 The client

`connect`: a ClientHello in the clear (record version 3.1): a random, a
random 32-byte session id (middlebox compatibility), the one cipher suite,
the null compression, server_name when `host` is not empty,
supported_groups [x25519], signature_algorithms [0x0403, 0x0807],
supported_versions [0x0304], a key share of X25519. The ServerHello must
echo the session id and carry 0x1303, null compression, supported_versions
0x0304 and an X25519 key share; a HelloRetryRequest (its random, §4.1.3)
is refused with handshake_failure. Then EncryptedExtensions; a
CertificateRequest, if any, is answered with an empty Certificate (this
end has no certificate of its own); the server's Certificate, checked
(§6) before the next message is read; CertificateVerify, verified with
the leaf's key (decrypt_error otherwise); Finished, checked in constant
time. The client sends a ChangeCipherSpec, its Finished, and switches to
the application keys.

### 5.5 After the handshake

`read` passes over NewSessionTicket (no resumption) and follows KeyUpdate
(§4.6.3): the read keys move to the next secret, and an update_requested
is answered with a KeyUpdate of its own under the old write keys, then the
write keys move. Any other handshake message is unexpected_message.

### 5.6 Alerts

A failure the peer caused is answered with a fatal alert (§6.2): the
codes are §6's (unexpected_message 10, bad_record_mac 20, handshake_failure
40, bad_certificate 42, illegal_parameter 47, decode_error 50,
decrypt_error 51, protocol_version 70, internal_error 80,
missing_extension 109). After one, every read and write fails.

## 6. The X.509 parser, P-256, and what is constant-time

### 6.1 Certificates

`der.gyr` reads distinguished DER (X.690 §10): one-byte tags, minimal
lengths (short form below 128, the long form with at most three bytes and
no leading zero), nothing past its input. `x509.gyr`'s `x509_parse(der)`
gives a `Cert` whose fields are views of `der`: the tbsCertificate as
signed, the signature algorithm (ALG_P256 for ecdsa-with-SHA256,
ALG_ED25519, else ALG_OTHER) and the signature's bits, issuer and subject
as DER, the validity's two times as written, the key's algorithm
(id-ecPublicKey on prime256v1 with a 65-byte key, id-Ed25519 with 32) and
key, basicConstraints' cA, and subjectAltName's names. The two signature
algorithms (outer and in tbsCertificate) must be the same (RFC 5280
§4.1.1.2). Extensions it does not know are walked past, critical or not
(§11).

A client checks the chain (`check_chain`, with `verify`): each certificate
parses; the leaf's key is P-256 or Ed25519 and, when `host` is given, one
of its subjectAltName dNSNames is the host (case aside, a leftmost `*.`
standing for one label; the common name is not looked at, RFC 6125
§6.4.4); each certificate after the leaf is a CA whose subject is the one
before's issuer and whose key verifies the one before's signature; and
the chain ends at a trust anchor: a certificate of `anchors` byte for
byte, or one whose subject is its issuer and whose key verifies it
(`x509_anchored`; an anchor is parsed from a copy of at most
`ANCHOR_MAX`, 2048 bytes). The validity's times are not compared with a
clock: a part has none it can trust (§11).

### 6.2 P-256

`p256.gyr` is new: numbers are eight 32-bit limbs; arithmetic modulo p and
modulo n is one Montgomery multiplication (CIOS, R = 2^256) with the
modulus an argument; points are projective, added by Renes, Costello and
Batina's complete formula for a = -3 (2016, Algorithm 4), which doubles
and adds the identity without a case of its own; a scalar multiplication
is a 4-bit fixed window, 64 digits from the top, each step four doublings
and one addition of a table entry. Signing takes RFC 6979's deterministic
nonce (§3.2, HMAC-SHA256), so a part needs no random number generator to
sign safely; the signature is s = k^-1 (e + r·d) mod n. Verification
checks 1 ≤ r, s < n, that the key is on the curve with both coordinates
below p, computes u1·G + u2·Q and compares its x mod n with r. DER
signatures are read strictly (positive minimal INTEGERs, nothing after
the SEQUENCE).

### 6.3 What is constant-time and what is not

As docs/crypto.md §5 does for RSA: constant-time means no branch and no
memory index depends on a secret; nothing here is checked against a
timing model, and the compiler's code is not inspected instruction by
instruction (§11).

Constant-time, handling secrets:

- ChaCha20 and Poly1305 (no secret-dependent branch or index; Poly1305's
  final reduction selects with a mask), and the tag comparison and every
  Finished comparison (`ct_eq`, time a function of the length only);
- X25519: the Montgomery ladder with a masked swap; its field,
  GF(2^255 - 19), is eight 32-bit limbs in Montgomery form over p256.gyr's
  Montgomery multiplication and masked additions (`x25519.gyr`), so it has
  P-256's properties below;
- Ed25519 signing: the base-point multiplication is the same ladder of
  complete additions with masked swaps; the reduction modulo L has no
  secret-dependent branch;
- P-256 key generation, ECDH and signing: the field and scalar arithmetic
  (Montgomery multiplication with a masked final subtraction, additions
  and subtractions that select with masks), the fixed window over a table
  read whole for each digit (`pick`), complete additions without cases,
  the inversions by Fermat's exponents (public: the branches are on the
  exponent's bits, not on the number), and s's arithmetic.

Not constant-time, and need not be (their inputs are public):

- every verification (ECDSA's u1·G + u2·Q runs the same constant-time
  multiplication, but the checks around it return early), Ed25519's point
  decoding and its checks, X.509 parsing, the handshake's parsers;
- the projective-to-affine conversion's test for the identity (public at
  that point: the point's x is the signature's r);
- RFC 6979's loop that draws a candidate below n (it repeats with
  probability about 2^-32; the candidate's rejection says nothing of the
  accepted one), and the retries for r or s of zero (probability 2^-256).

Not constant-time and secret: on a part, what the backend does with the
64-bit arithmetic. On Thumb and on an RV32 part with M (the ESP32-C3, the
RP2350's Hazard3) a 64-bit product is `__mul64`, a fixed sequence of
multiplications (`__umull` by 16-bit halves on ARMv6-M; `mul`/`mulhu` on
RV32, docs/thumb.md §6.6, docs/rv32.md §6.6), so the field code keeps its
property there; on an RV32 part without M `__mul64` multiplies by shift
and add, branching on the multiplier's bits, and X25519, Ed25519 and
P-256 are not constant-time.
No division touches a secret. On the AArch64 and x86-64 hosts the
products are single instructions.

## 7. Memory: `tls.mem` and `[memory] tls`

Everything std.tls keeps per connection is in `tls.mem`, CONNECTIONS
slots, each an element of three statics: the receive buffer (`RX` =
16 645 bytes: a record's header and the largest ciphertext a peer may send,
§5.2; a peer is not asked for smaller records, so it must hold one whole),
the send buffer (`TX` = `TX_PLAIN` + 22: 2 048 bytes of plaintext, the
header, the content type and the tag) and the state (the two directions'
secrets, keys, IVs and sequence numbers, the transcript, the plaintext
window, the record being made, the flags). A Conn holds its stream and
its slot's number; `accept` and `connect` take the first free slot (Busy
when none is), `close` gives it back with its secrets wiped.

```toml
[memory]
tls = { connections = 4 }      # 1 to 64; tls.mem's own: 2
```

`modules_configure` puts gyr.toml's count into tls.mem's CONNECTIONS as
it does `[memory] net` (docs/net.md §3). Every static of tls.mem is an
array of CONNECTIONS elements and nothing else lives there, so `gyr size`
prints std.tls's RAM per connection on a line of its own:

    tls      ram 38086 bytes: 2 connections x 19043

(`print_tls`, beside `print_net`, in `src/thumb_out.c` for Thumb and RV32
images, and `tls ram …` in `src/a64_out.c`'s table of a host image,
x86-64's too: tls.mem's bytes divided by the connections). Nothing for a
program without std.tls. The numbers of `test/tls/c3/https.gyr` (the web
server gate with tls on the ESP32-C3) and `test/tls/https/https.gyr` (on
the Mac), at the last run:

| target | per connection | of it: RX, TX, state |
|---|---|---|
| esp32c3 | 19 043 bytes (plan: ≤ 24 KB) | 16 645, 2 070, 328 |
| macos-aarch64 | 19 059 bytes | 16 645, 2 070, 344 |

test/tls/run.sh prints both and fails above 24 KB on the C3. What a
handshake keeps while it runs (the ephemeral key, the messages being
built, about 1.5 KB) is in the state of the task that awaits `accept` or
`connect`, which `gyr size --tasks` shows, not in tls.mem.

## 8. Random numbers

The server's random and X25519 key, the client's random, session id and
key come from `random` (`rand.gyr` on a part: std.crypto.rng's `next()`,
the part's true RNG where its manifest lists one — the RP2350's TRNG, the
ESP32-C3's RNG — and otherwise the software generator, which is as
unpredictable as its seed: such a part must seed it, docs/accel.md §3.4;
`rand.host.gyr` on a host: os.sys's `random`, arc4random_buf on macOS and
getrandom(2) on Linux). ECDSA's nonce is RFC 6979's and needs none.

## 9. Tests

### 9.1 The primitives against their standards

The vectors are the documents' bytes, copied from their text or read from
Project Wycheproof's tables (made by `test/tls/vectors/extract.sh`, not in
the suite); nothing is computed by the code under test.

`std/tls/tests/` (`gyr test std`, in the simulator on the RP2350, the
RP2040 and, with --target, the ESP32-C3; and natively in
test/host_corpus.sh): RFC 8439 §2.3.2, §2.4.2, §2.5.2, §2.6.2, §2.8.2,
A.3's eleven Poly1305 vectors and A.5; RFC 4231's HMAC-SHA256 cases 1 and
6; RFC 5869's cases 1-3; FIPS 180-4's SHA-512 of "abc" and of the 896-bit
message; and §9.2.

`test/tls/vectors/vectors.gyr` (natively, `test/tls/run.sh`): RFC 7748 §5.2
and its iterations after 1 and 1 000, §6.1; RFC 8448 §3's key pairs and
their shared secret; Wycheproof's 518 X25519 cases; RFC 8032 §7.1's TEST
1, 2, 3 and 1024 and Wycheproof's 210 Ed25519 cases; RFC 6979 A.2.5's
P-256 key and its SHA-256 signatures of "sample" and "test", exactly;
Wycheproof's 481 ECDSA P-256 SHA-256 cases (the three with signatures of
more than 160 bytes left out). X25519, Ed25519 and P-256 run natively:
1 200 of their operations take seconds natively and hours in the
simulator (§11).

### 9.2 The handshake against RFC 8448

`std/tls/tests/rfc8448.gyr`. RFC 8448 §3 is the simple 1-RTT handshake
with x25519, TLS_AES_128_GCM_SHA256 and an RSA certificate: its
SHA-256 key schedule is ours, its record protection and signature are
not. Checked, each from the trace's messages and its ECDHE value: the
early secret; the handshake secret; the transcript hash of
ClientHello..ServerHello; the client and server handshake traffic
secrets; their keys at 16 bytes (AES-128's; ours asks the same label for
32) and IVs; the server's Finished over ClientHello..CertificateVerify,
and that it is the trace's Finished message; the master secret; the
transcript hash to the server's Finished; the client and server
application traffic secrets; the exporter master secret; the server's
application key and IV; the client's Finished; the resumption master
secret over ClientHello..client Finished. The ECDHE value from the
trace's two key pairs is §9.1's (X25519 natively). Not checked: the
records' bytes (AES-GCM), the RSA CertificateVerify, the
NewSessionTicket.

### 9.3 Server and client over a pipe

`test/tls/pipe/pipe.gyr` (natively): std.tls's server and client against
each other over `std.test.pipe.wire`, a duplex stream in memory (two rings
of `WIRE` bytes in its statics; a read waits on its direction's flag, a
write sets it; `await join(server, client)` under `.block()`): a P-256 and
an Ed25519 self-signed server, a leaf under a CA alone and with the CA
after it, data both ways, close_notify; the client's refusals (a chain no
anchor vouches for, a host the certificate does not name: bad_certificate,
which the server hears as Alert), and `verify = false`.
`test/tls/c3pipe/pipe.gyr` is its P-256 handshake and exchange on the
simulated ESP32-C3, on the RV32 backend: 361 M cycles for both ends at the
last run (test/tls/run.sh prints the number).

### 9.4 The record layer under a fuzzer

`sh test/tls/fuzz.sh GYR ROOT SECS` (`SEED=N` for one seed, `ROOTS=1`
for a `--check-roots` build): `test/tls/fuzz/fuzz.gyr`, natively, rounds
of three kinds for SECS seconds from xorshift32 seeded anew each run:

- feed: a server reads, a few hundred bytes at a time, the client's own
  ClientHello record (captured at the start from `tls.connect`) with bits
  flipped (a few, sometimes up to 40) and now and then a length byte set
  to anything, then up to five records of random types (mostly 20 to 23)
  and lengths (sometimes up to 17 000) with random contents, the whole cut
  anywhere;
- garbage: the same without the ClientHello;
- noise: a server and a client over `std.test.pipe.wire` with one byte in
  50 to 2 050 having a bit flipped (`wire.noise`), a handshake, data both
  ways, close_notify. The wire's deadlock rule (a read whose other end
  waits for what this end has not written is `Err(Timeout)`) ends a round
  whose flipped length leaves both ends waiting.

Every round must end with Ok or an Error; a trap, a hang or a crash fails
the script with the seed. The suite runs five seconds of it; the
60-second runs are recorded in `test/tls/fuzz.txt`.

### 9.5 The HTTPS gate

§10.

## 10. HTTPS: the Phase 3 server with tls

`test/tls/https/https.gyr`: test/os/http's server (the Phase 3 web server
on a host, docs/net.md §14) with each connection wrapped by `tls.accept`
under `test/tls/certs/p256.cred` (a self-signed P-256 certificate for
localhost, gyr.local and 127.0.0.1, loaded with from_bytes), std.http's
keep-alive loop over the `Conn` unchanged, and close_notify at the end;
it serves the connections its argument says, one after another, and
exits with the number that failed. `test/tls/run.sh` builds it for the
machine's own host, starts it, and runs curl (a test-only tool; on the
Mac /usr/bin/curl, curl 8.14.1 with LibreSSL 3.3.6, which has no
`--tlsv1.3` but negotiates it) twice with `--cacert p256.pem`: /temp and
/ over one kept-alive connection, then / with `Connection: close`; the
bodies must be the reading and the gate's page, and curl's report must
show TLS 1.3 with CHACHA20-POLY1305, the certificate verified and the
connection reused. `test/tls/c3/https.gyr` is the same server on the
ESP32-C3 (its tls line, §7); it is checked and sized, not run (the
simulator has no TLS client to point at it; §11 has the handshake's
cycles there).

The reverse: std.tls's client (`test/tls/client/client.gyr`) against
`openssl s_server -tls1_3 -www` with the P-256 and the Ed25519
certificates, and with the CA's leaf and the CA as its chain (the client
trusting the CA), each giving `HTTP/1.0 200 ok` and close_notify; and the
CA's leaf under the P-256 certificate as anchor, refused (Certificate).
It runs when an OpenSSL 3 or later is there (`OPENSSL`; on the Mac
Homebrew's).

## 11. Limits and deviations

- One cipher suite, one group, two signature schemes; no RSA, so the
  client cannot verify the chains of most public CAs (it talks to servers
  whose chains are ECDSA P-256 or Ed25519 all the way).
- No HelloRetryRequest from the server: a client must send an X25519 key
  share in its first ClientHello (curl, OpenSSL, LibreSSL, browsers do).
- No session resumption, no PSK, no 0-RTT, no client certificates of its
  own (an empty Certificate answers a request), no ALPN (HTTP/1.1 is what
  both ends speak without it), no record_size_limit or max_fragment_length
  (so the receive buffer is a whole record).
- No validity check against a clock, no name constraints, no key usage
  check, no revocation; unknown critical extensions are not refused.
- Speed on a part: the field code's 64-bit products are the backend's
  `__mul64` on a 32-bit part. Measured on the simulated ESP32-C3 (`gyr
  test --target esp32c3`): one X25519 30 M cycles, one P-256 signature
  61 M, one Ed25519 signature 112 M; a server's handshake (two X25519s
  and a signature) is about 120 M cycles, 0.8 s at 160 MHz. (The draft's
  X25519, TweetNaCl's sixteen limbs of i64 with checked arithmetic, took
  1 037 M.) A whole handshake over the pipe in the simulator takes a
  minute of wall time, so the suite runs the vectors and the pipe
  natively and the simulator runs the symmetric primitives and the key
  schedule.
- `close` cannot send close_notify (a plain function); `shutdown` does.
- A handshake message may be up to the receive buffer less 512 bytes.
