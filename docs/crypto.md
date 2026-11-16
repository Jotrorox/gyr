# Host-side cryptography — SHA-256, RSA, RSASSA-PSS, the Secure Boot V2 signature block

This file is the spec of `src/sha256.c`, `src/rsa.c` and `src/crypto.c`:
the cryptography the compiler itself needs on the host in Phase 3.
`sha256.c` is the digest an ESP32 application image ends with (task 57)
and the hash of everything below. `rsa.c` is a fixed-limit bignum,
Montgomery multiplication, a constant-time modular exponentiation, RSA
keys read from PEM, RSASSA-PSS with SHA-256 and MGF1-SHA-256, and the
signature block of Espressif's Secure Boot V2 as the ESP32-C3 implements
it (task 67, step two). `crypto.c` is `mote crypto`, the command that
dumps what the other two compute. The image writer (task 57), `mote flash
--secure` and `mote fuse` (task 67) are not here: they call the headers
`src/sha256.h` and `src/rsa.h`. The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

The plan (task 57): "the SHA-256 appended digest (the host side needs
SHA-256 in C now, so sha256.c lands here at ~200 lines and is reused for
secure boot later)". Task 67: "host-side signing for Secure Boot V2 as
the C3 implements it, which is RSA-PSS with a 3072-bit key (the C6 also
accepts ECDSA, the C3 does not): a bignum and RSA-PSS implementation in C
in the compiler (rsa.c, ~1 500 lines over sha256.c from task 57, with a
constant-time modular exponentiation and test vectors from the standard),
the signature block appended to the image in the ROM's expected format".

The standards: FIPS 180-4 (SHA-256); RFC 8017 (PKCS #1 v2.2: the
primitives of §5, RSASSA-PSS of §8.1, EMSA-PSS of §9.1, MGF1 of B.2.1,
the key syntax of A.1); RFC 5208 (PKCS #8) and RFC 5280 §4.1.2.7
(SubjectPublicKeyInfo); RFC 7468 (PEM) and RFC 4648 (base64); ITU-T X.690
(DER). The signature block: "Secure Boot v2" in the ESP-IDF Programming
Guide for the ESP32-C3, section "Signature Block Format"
(https://docs.espressif.com/projects/esp-idf/en/stable/esp32c3/security/secure-boot-v2.html,
read on 2026-11-16), with the three points that page leaves open taken
from `espsecure` of esptool (`espsecure/__init__.py`), Espressif's own
signer: which CRC32, what "R" is, and the byte order of the signature
(§7.1).

Everything is libc only and allocates nothing: numbers are arrays of a
fixed number of limbs in the caller's storage or on the stack.

## 1. What is where

| file | what |
|---|---|
| `src/sha256.h`, `src/sha256.c` | SHA-256: `sha256_init`, `sha256_update`, `sha256_final`, `sha256` (§2) |
| `src/rsa.h`, `src/rsa.c` | the bignum `bn_*` (§3), keys `rsa_key_pem`, `rsa_pub_pem`, `rsa_key_set`, `rsa_pub_set` (§5), the primitives `rsa_public`, `rsa_private`, PSS `rsa_pss_sign`, `rsa_pss_verify` (§6), `rsa_random`, the block `rsa_sb2_*` and `rsa_crc32` (§7) |
| `src/crypto.c` | `mote crypto` (§8) |
| `test/unit/test_sha256.c`, `test/unit/test_rsa.c`, `test/crypto/` | the tests (§9) |

## 2. SHA-256

`sha256.c` is FIPS 180-4 with the standard's names: the functions of
§4.1.2, the constants of §4.2.2, the initial value of §5.3.3, the padding
of §5.1.1, the schedule and rounds of §6.2.2.

```c
struct sha256 s;
sha256_init(&s);
sha256_update(&s, data, n);     /* any number of times, pieces of any size */
sha256_final(&s, out);          /* 32 bytes; s is wiped */
sha256(data, n, out);           /* the three in one */
```

The state holds the eight words, the count of bytes taken (a `uint64_t`:
a message of up to 2^61 bytes) and the bytes of a block not yet full.
`sha256_update` is streaming-safe: the digest does not depend on how the
message is cut (test_sha256 cuts the 896-bit message at every place).
`sha256_final` zeroes the state, because the state of the hash of
RSASSA-PSS has held the salt; to hash again, call `sha256_init`. The work
depends on the length of the message alone.

## 3. The bignum

A number is `k` 32-bit limbs, least significant first, in an array of
`uint32_t`; products of two limbs are taken in `uint64_t`, so the code is
plain C11 on any host. `k` is public: it follows from the size of a
modulus. The limits:

| define | value | what |
|---|---|---|
| `RSA_MAX_BITS` | 4096 | the largest modulus (and so any number of a key) |
| `RSA_MIN_BITS` | 1024 | the smallest modulus a key may have |
| `RSA_MAX_LIMBS` | 128 | `RSA_MAX_BITS / 32` |
| `RSA_DER_MAX` | 4096 | bytes of a key's DER encoding (a 4096-bit PKCS#8 key has about 2 400) |
| `CRYPTO_KEY_MAX` | 16384 | bytes of a key file `mote crypto` reads |

A key over a limit is an error that names the limit: "the key's modulus
has 8192 bits: more than RSA_MAX_BITS (4096)". The functions (`rsa.h`
states each one's contract):

- `bn_add`, `bn_sub`: over `k` limbs, returning the carry or the borrow;
  `bn_select(r, a, b, mask)`: `a` or `b` by an all-ones or zero mask;
  `bn_equal`.
- `bn_mul`: the schoolbook product, `ka + kb` limbs.
- `bn_mod(r, a, ka, m, k)`: `a mod m` by binary long division: for each
  bit of `a` from the top, the remainder is doubled, takes the bit, and
  `m` is subtracted under a mask when it fits. Slow (`32 ka` steps of `k`
  limbs) and used only where a number first has to be brought below a
  modulus: R² mod m, the message mod p and mod q.
- `bn_n0inv(m0)`: `-m0⁻¹ mod 2^32` by four Newton steps: Montgomery's M′.
- `bn_mont_rr(rr, m, k)`: `R² mod m` for `R = 2^(32 k)`, as `bn_mod` of
  `2^(64 k)`.
- `bn_mont_mul(r, a, b, m, n0, k)`: `a b R⁻¹ mod m`, coarsely integrated
  operand scanning (Koç, Acar, Kaliski, "Analyzing and comparing
  Montgomery multiplication algorithms", 1996) over `k + 2` limbs, with
  one final subtraction of `m` taken under a mask.
- `bn_modexp(r, base, e, ke, m, k)`: `base^e mod m` for an odd `m` and
  `base < m` (§4).
- `bn_from_be`, `bn_to_be`, `bn_to_le`: bytes; `bn_bits` (variable time,
  for sizes); `bn_wipe`: zeroes through a `volatile` pointer.

## 4. The exponentiation, and what is constant-time

`bn_modexp` is a fixed window of 4 bits over Montgomery multiplication:

1. `tab[i] = base^i` in Montgomery form for `i = 0..15` (15
   multiplications, always);
2. for each of the `8 ke` windows of the exponent, from the top: four
   squarings, then one multiplication by `tab[w]`. `tab[w]` is read by
   going through all sixteen entries and keeping the one whose index
   equals `w` under a mask computed without a branch. A window of zero
   multiplies by `tab[0]`, which is one: no window is skipped;
3. one multiplication by 1 leaves Montgomery form.

Every limb of the exponent is walked, leading zeros too: the caller says
how many limbs (`ke`), not the exponent's value.

**Constant-time**, meaning that the sequence of instructions and of
memory addresses depends only on the limb counts (`k`, `ke`, the sizes of
the key, which are public) and not on the values of the limbs:

- `bn_add`, `bn_sub`, `bn_select`, `bn_equal`, `bn_mul`, `bn_mod`,
  `bn_mont_rr`, `bn_mont_mul` (its final subtraction is always computed
  and chosen by a mask), `bn_modexp` (no branch on an exponent bit, no
  table index from one), `bn_n0inv`;
- `rsa_private` (§6.1) up to its last check: both halves of the CRT with
  their reductions, the recombination (a subtraction whose borrow selects
  an addition of p under a mask), and the exponentiation with `d` for a
  key without CRT values, which walks all `k` limbs of `d`.

**Not constant-time**, by design or by limit, and so not to be relied on:

- loading a key: base64 decoding (a branch per character), the DER reader
  (lengths of the integers, so the bit lengths of d, p, q, dP, dQ, qInv),
  the checks of §5 (`bn_bits`, comparisons that end in a branch, the
  product p q compared with n);
- the verify-after-sign comparison's outcome (a branch on whether the
  signature verified: it does, unless the key is inconsistent or a fault
  struck), and the comparison `in < n` on the message representative,
  whose outcome is public;
- everything on public values: `rsa_public` (it walks only the
  significant limbs of e), `rsa_pss_verify`, `rsa_pss_check` (it returns
  at the first failed check), the block's parser, every dump;
- EMSA-PSS encoding as such is straight-line code, but no claim is made
  for it: its only secret is the salt, which is not a long-term one;
- what C cannot promise: the compiler may turn a mask into a branch (the
  code is written so that clang and gcc at `-O2` have no reason to; no
  test inspects the machine code), and a processor whose multiplier takes
  a data-dependent time leaks through `uint64_t` products;
- there is no blinding of the base or of the exponent: an attacker who
  can measure power or electromagnetic emission of the signing machine,
  or inject faults beyond what the verify-after-sign check catches, is
  outside what this code defends against. The cache and timing channels
  of a co-tenant are what the above is for;
- secrets are wiped from the stack and from a key with `bn_wipe` on a
  best-effort basis (registers and spilled copies are the compiler's).

The signing key is a file on the developer's or the build machine's disk;
the device holds only the public key's digest (§7.3).

## 5. Keys

```c
struct rsa_pub { int bits, k; uint32_t n[RSA_MAX_LIMBS], e[RSA_MAX_LIMBS]; };
struct rsa_key { struct rsa_pub pub; uint32_t d[...]; int crt, h; uint32_t p[...], q[...], dp[...], dq[...], qinv[...]; };
```

`rsa_key_pem` reads the first PEM block (RFC 7468) of a text; text
before the block is ignored (the test keys say there that they are test
keys). The labels:

| label | syntax | read by |
|---|---|---|
| `RSA PRIVATE KEY` | PKCS #1 `RSAPrivateKey` (RFC 8017 A.1.2), version 0: two primes | `rsa_key_pem`, `rsa_pub_pem` (its public half) |
| `PRIVATE KEY` | PKCS #8 `PrivateKeyInfo` (RFC 5208 §5) whose algorithm is `rsaEncryption` (1.2.840.113549.1.1.1), around the same `RSAPrivateKey` | `rsa_key_pem`, `rsa_pub_pem` |
| `PUBLIC KEY` | `SubjectPublicKeyInfo` with `rsaEncryption` around `RSAPublicKey` | `rsa_pub_pem` |
| `RSA PUBLIC KEY` | PKCS #1 `RSAPublicKey` (RFC 8017 A.1.1) | `rsa_pub_pem` |

Not read, each with an error that says so: an encrypted key (RFC 1421
headers with `Proc-Type:`, or `ENCRYPTED PRIVATE KEY`: decrypt it first,
mote asks for no passphrase), a multi-prime key (version 1), a key of
another algorithm (an EC key, or an `id-RSASSA-PSS` key), any other
label. The base64 decoder takes white space anywhere and padding at the
end only; the DER reader takes definite lengths of up to three bytes and
checks every length against the bytes that are there.

The checks, at load (`rsa_pub_set` and `rsa_key_set` take the numbers as
big-endian bytes and make the same checks):

- the modulus has `RSA_MIN_BITS` to `RSA_MAX_BITS` bits and is odd;
- e is odd, at least 3 and below n;
- d is from 1 to n − 1;
- with CRT values: p and q are odd, n = p q (computed), dP < p, dQ < q
  and neither zero, qInv < p. `h` is the limb count of the larger prime.

That dP, dQ and qInv are the right numbers is not checked at load: a key
whose are not makes signatures that fail the check of §6.1, and nothing
is returned. `rsa_key_set` makes a key from n, e and d alone (`crt` is
0): the form of the CAVP signature vectors, and the reference the CRT is
tested against. `rsa_key_wipe` zeroes a key.

The public key of a private key is its n and e: `key.pub`.

## 6. The primitives and RSASSA-PSS

### 6.1 RSAVP1 and RSASP1

`rsa_public(pub, out, in)` is `in^e mod n`, refused (−1) when `in >= n`.

`rsa_private(key, out, in)` is `in^d mod n`. With CRT values (RFC 8017
§5.1.2, step 2.b):

    m1 = (c mod p)^dP mod p        m2 = (c mod q)^dQ mod q
    h  = qInv (m1 − m2) mod p      m  = m2 + q h

each exponentiation over `h` limbs: about a quarter of the work of the
one with d. **Verify after sign:** the result is then raised to e and
compared with the input; only when they are equal is it returned.
Otherwise `out` is zero and the function returns −1. A fault in one half
of the CRT, or a wrong CRT value, would otherwise give a signature from
which a prime follows by one gcd (Boneh, DeMillo, Lipton, 1997).

### 6.2 EMSA-PSS and the signature

The scheme is fixed: hash SHA-256 (hLen 32), mask generation MGF1 with
SHA-256, trailer 0xBC. The salt length is a parameter of every function;
Secure Boot V2's is `RSA_PSS_SALT`, 32.

`rsa_pss_sign(key, mhash, salt, slen, sig, …)` takes the SHA-256 of the
message, not the message (the caller has hashed the image already, and
the block wants that digest too), and the salt itself, so that a test
with a given salt has one right answer. The caller supplies the
randomness: `rsa_random(buf, n)` reads `n` bytes of `/dev/urandom`.
RFC 8017 §8.1.1 and §9.1.1, with emBits = modBits − 1:

    H  = SHA-256(00 00 00 00 00 00 00 00 || mHash || salt)
    DB = PS || 01 || salt                       PS: emLen − sLen − 34 zero bytes
    EM = (DB xor MGF1(H, emLen − 33)) || H || BC, the top 8 emLen − emBits bits cleared
    S  = EM^d mod n, as k bytes, big-endian

"Encoding error" (emLen < sLen + 34) is an error that names the key size
and the salt length. `sig` is `rsa_bytes(&key->pub)` bytes.

`rsa_pss_verify(pub, mhash, slen, sig, siglen)` is §8.1.2 and §9.1.2: 0
for a valid signature, −1 otherwise, with no reason given. It refuses a
signature that is not exactly k bytes, one that is not below n, a message
representative that does not fit emLen, a trailer that is not 0xBC, top
bits that are not clear, a PS that is not zeros followed by 01 at the
place the salt length `slen` puts it, and an H that differs. The salt
length is exact: a signature made with another one is not valid.

`rsa_pss_encode` and `rsa_pss_check` are the two halves of EMSA-PSS on
their own.

## 7. The signature block of Secure Boot V2

### 7.1 The layout

From Espressif's table ("Content of a RSA Signature Block"); all numbers
little-endian:

| offset | size | content |
|---|---|---|
| 0 | 1 | magic byte, 0xE7 |
| 1 | 1 | version, 0x02 (0x01 was Secure Boot V1; `espsecure` writes 0x03 for an ECDSA block, which the C3 does not accept) |
| 2 | 2 | padding, reserved, zero |
| 4 | 32 | SHA-256 of the image content alone, without the signature block (§7.2) |
| 36 | 384 | the RSA public modulus n |
| 420 | 4 | the RSA public exponent e |
| 424 | 384 | precomputed R, derived from n |
| 808 | 4 | precomputed M′, derived from n |
| 812 | 384 | the RSASSA-PSS signature (RFC 8017 §8.1.1) of the image content: SHA-256, MGF1, salt length 32, trailer 0xBC |
| 1196 | 4 | CRC32 of the preceding 1196 bytes |
| 1200 | 16 | zero padding to 1216 bytes |

What the table does not say, from `espsecure` (which makes the blocks
the ROM accepts; its pack format is `<BBxx32s384sI384sI384s`, then the
CRC, then 16 zero bytes):

- **R** is `2^(2 · 3072) mod n`: Montgomery's R² for R = 2^3072 ("rr";
  `espsecure` calls it `rinv` and computes `(1 << (key_size * 2)) % n`).
  3072 bits are 96 whole 32-bit limbs, so this is `bn_mont_rr` of n;
- **M′** is `−n⁻¹ mod 2^32` (`bn_n0inv` of the lowest limb of n);
- **the signature** is the integer S stored little-endian: the bytes of
  RFC 8017's signature, reversed;
- **the CRC32** is zlib's: polynomial 0x04C11DB7 reflected (0xEDB88320),
  start value and final complement 0xFFFFFFFF, check value 0xCBF43926 for
  "123456789" (`rsa_crc32`). It is not the CRC-32/MPEG-2 of `uf2.h`.

Not verified here: that a C3's ROM accepts a block of mote's. No board is
attached; the evidence is §9's (the layout against the table, `espsecure`'s
formulas recomputed, OpenSSL verifying the block's signature by the
command Espressif's page gives). Task 67's board run is that test.

### 7.2 Where a block goes (for the image writer)

Not built here: `src/esp_secure.c` does it, and docs/esp.md §13.2 is the
exact rule (the padding segment of an application, 0xFF for a
bootloader, appending). Stated here because the digest is the caller's. The block
"starts on a 4 KB aligned boundary and has a flash sector of its own";
"the signature is calculated over all bytes in the image including the
padding bytes". An application image is padded to the flash MMU page size
(64 KB by default: "secure padding") before it is hashed; `espsecure`
pads whatever it is given to a multiple of 4096 with 0xFF. Up to three
blocks (`RSA_SB2_BLOCKS`) follow one another from the start of the
sector (`RSA_SB2_SECTOR`, 4096 bytes); "the remainder of the signature
sector is erased flash (0xFF)". So a signed image is

    image, padded | block 0 | [block 1 | block 2] | FF … to 4096

and the digest handed to `rsa_sb2_block` is the SHA-256 of the padded
image, the bytes before the sector.

### 7.3 The functions

```c
int rsa_sb2_values(pub, n[384], &e, rr[384], &mprime, err, errlen);
int rsa_sb2_block(out[1216], key, digest[32], salt[32], err, errlen);
int rsa_sb2_parse(block[1216], &b, err, errlen);
int rsa_sb2_verify(block[1216], digest_or_NULL, err, errlen);
void rsa_sb2_key_digest(block[1216], out[32]);
```

`rsa_sb2_values` gives what the block holds of a key, in the block's
byte order. It refuses a key that is not of 3072 bits (`RSA_SB2_BITS`)
and an e of more than 32 bits. `rsa_sb2_block` fills a block for a
digest: the values, the signature of the digest with the salt given
(`rsa_pss_sign`, so verified after signing), the CRC. Task 67 appends it
(§7.2) and has nothing else to compute.

`rsa_sb2_parse` checks the format as the ROM does ("a signature block is
valid if the first byte is 0xe7 and a valid CRC32 is stored at offset
1196") and more strictly: the version is 0x02, the reserved and padding
bytes are zero, the key is one (§5) of 3072 bits. `rsa_sb2_verify` then
checks that R and M′ are those of n (a block with a wrong R would make
the ROM's hardware multiplier compute something else), that the digest is
the one given when one is given, and that the signature verifies under
the block's key.

Whether that key is the device's is not in the block: the eFuse holds
"the SHA-256 digest of the public key … calculated from the 776-byte
signature block (offset 36 to 812, including the public key modulus,
exponent, and the precomputed R and M′ values)" in a `BLOCK_KEYx` whose
purpose is `SECURE_BOOT_DIGESTx`. `rsa_sb2_key_digest` computes it;
`mote crypto key` prints it. Burning it is task 67's third step.

## 8. `mote crypto`

The dumps of this pass. Nothing here touches a device.

| command | what |
|---|---|
| `mote crypto sha256 FILE…` | a line `DIGEST  FILE` per file, as sha256sum prints it |
| `mote crypto key KEY.pem` | the public key of any PEM form of §5: n, e, and for a 3072-bit key Secure Boot V2's R, M′ and the key digest of §7.3. Never a private value |
| `mote crypto sign --key KEY.pem [--salt HEX] [-o SIG] FILE` | the RSASSA-PSS signature (salt 32) of FILE's SHA-256: printed with the digest and the salt, or with `-o` written as k raw bytes, big-endian (what `openssl dgst -sign` writes) |
| `mote crypto verify --key KEY.pem SIG FILE` | exit 0 and one line when SIG is that signature (the key: private or public), else exit 1 |
| `mote crypto block --key KEY.pem [--salt HEX] [-o OUT] FILE` | the signature block for FILE taken as the padded image: dumped field by field after it has been read back and verified, or with `-o` written as 1216 bytes |
| `mote crypto dump-block FILE` | FILE is a block (1216 bytes), or ends with a signature sector (a multiple of 4096 bytes): each block of the sector dumped and verified, against the SHA-256 of the bytes before the sector when there are any |

`--key FILE` and `--salt HEX` are the two options the command adds. The
salt is 32 bytes as 64 hex digits; without `--salt` it is 32 bytes of
`/dev/urandom`, so two signatures of one file differ and both verify.
`--salt` is for tests and for reproducing a signature; a salt must not
be chosen by an attacker, and need not be secret afterwards (it is
recoverable from the signature). Numbers are printed big-endian, 32
bytes a line, whatever their order in the block.

Exit codes: 0; 1 when a key, a signature or a block is not valid (one
line `mote: crypto: …` on stderr); 2 for a command line that is not one
or a file that cannot be read or written.

The names: `mote sign` is doc.pdf's command for host images and `mote
fuse` and `mote flash --secure` are task 67's; `mote crypto` is none of
them and stays the tool that shows the numbers. Signing an image, with
its padding and its sector, is `mote build --secure` and `mote flash
--secure` (docs/esp.md §13), which also check the key file's mode.

## 9. Tests

- `test/unit/test_sha256.c`: FIPS 180-4's "abc" and 448-bit message, the
  896-bit message and the million 'a' of NIST's examples, the empty
  message; the million fed in pieces of 1 to 999 bytes; the 896-bit
  message cut at every place; lengths 0 to 199 in one piece and byte by
  byte.
- `test/unit/test_rsa.c`, in order:
  - the bignum's identities: (a + b) − b = a with carry and borrow,
    commutativity and distributivity of `bn_mul`, (q m + r) mod m = r,
    m0 · M′ = −1 mod 2^32, Montgomery form in and out and a Montgomery
    product against multiply-and-divide, R² against its definition,
    Fermat's theorem for the Mersenne primes 2^127 − 1 and 2^521 − 1,
    two powers worked out with Python's `pow`, the window against a
    square-and-multiply of `bn_mul` and `bn_mod`, the byte conversions;
  - keys: the test key from its PKCS#1, PKCS#8 and public files gives one
    key; every error of §5 from hand-made PEM and DER, the limits by
    name;
  - `test/crypto/pss.txt`, the vectors with SHA-256, made by
    `test/crypto/extract.sh` from their publishers' files (the script
    names the URLs): NIST CAVP `SigGenPSS_186-3.txt` (FIPS 186-4 RSA
    vectors), 2048 bits with a 20-byte salt and 3072 bits with a 32-byte
    salt, ten each: signing with the given d and salt must give exactly
    S; NIST CAVP `SigVerPSS_186-3.rsp`, 2048 bits (salt 32) and 3072 bits
    (salt 0), eighteen each with their P/F results (message, signature
    or e changed, the EM's format broken); Wycheproof
    `rsa_pss_3072_sha256_mgf1_32_test.json`, 108 cases at exactly Secure
    Boot V2's parameters. The test counts them: 20 made, 69 valid, 75
    refused. RFC 8017 itself has no vectors, and those of PKCS #1 v2.1
    (`pss-vect.txt`) are SHA-1;
  - the 3072-bit test key: the CRT and the plain exponentiation give the
    same signature; the signature raised to e is the encoding; another
    message, signature, length or salt length does not verify; salts
    from 0 to the longest (350 bytes) and one more; each CRT value wrong
    in turn gives no signature (verify after sign); `rsa_random`;
  - the block: every field read at the offsets of §7.1 with nothing of
    the parser, R recomputed as (2^3072 mod n)² mod n, the CRC's check
    value; parsed and verified; one field broken at a time.
- `test/crypto/*.mt`: golden cases of `mote crypto` (a digest, a
  signature and a block's dump under a fixed salt, the refusals).
- `test/crypto/run.sh`: the commands that need more than one file: the
  key dumps (`expected/key.txt`), a signature written and verified, a
  block written and dumped, an image with its sector (one block, two),
  the image changed under its block, every refusal.
- `test/crypto/openssl.sh`: with an `openssl` on PATH (skipped with a
  line without one), each way: mote's signature verified by `openssl
  dgst -sha256 -sigopt rsa_padding_mode:pss -verify`, OpenSSL's by `mote
  crypto verify`; the block's signature by the `openssl pkeyutl -verify`
  command of Espressif's page; mote's modulus against OpenSSL's; and the
  same with keys OpenSSL makes on the spot, of 2048, 3072 and 4096 bits
  in both private forms.

The fixtures `test/crypto/test3072.pem` (with `test3072.pk8.pem` and
`test3072.pub.pem`, the same key), `second3072.pem` and `third3072.pem`
(the second and third key of a signature sector, docs/esp.md §13.9) and
`test2048.pem` are **test keys**,
made once with `openssl genrsa` and public by being in this repository:
each says so in its first lines. Nothing a device trusts is ever signed
with them.
