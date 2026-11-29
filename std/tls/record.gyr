// std.tls: the key schedule (RFC 8446 §7.1-§7.3), the transcript hash
// (§4.4.1) and the protection of one record (§5.2-§5.3) with
// TLS_CHACHA20_POLY1305_SHA256. Plain functions over byte arrays: no
// waiting, no state of their own (docs/tls.md §4, §5).
use std.crypto.sha256
use tls.mem
use tls.mem.{Cipher, Hash}

// SHA-256 of the empty string (RFC 8446 §7.1's Derive-Secret over no
// messages).
const EMPTY_HASH: [u8; 32] = [
    0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
    0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55,
]

// ---- the transcript hash ------------------------------------------------------

const H0: [u32; 8] = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]

pub fn th_new() -> Hash { Hash { h: H0, buf: [0; 64], fill: 0, len: 0 } }

pub fn th_update(t: &mut Hash, data: &[u8]) {
    var fill = t.fill
    for b in data {
        t.buf[fill & 63] = b
        fill = (fill & 63) + 1
        if fill == 64 {
            sha256.compress(&mut t.h, &t.buf)
            fill = 0
        }
    }
    t.fill = fill
    t.len = t.len +% data.len() as u32
}

// The hash of what t has taken so far; t goes on unchanged.
pub fn th_digest(t: &Hash) -> [u8; 32] {
    var c = Hash { h: t.h, buf: t.buf, fill: t.fill, len: t.len }
    let len = t.len
    let one: [u8; 1] = [0x80]
    let zero: [u8; 1] = [0]
    th_update(&mut c, &one)
    while c.fill != 56 {
        th_update(&mut c, &zero)
    }
    let tail: [u8; 8] = [0, 0, 0, (len >> 29) as u8, (len >> 21) as u8, (len >> 13) as u8, (len >> 5) as u8, (len << 3) as u8]
    th_update(&mut c, &tail)
    var out: [u8; 32] = [0; 32]
    for i in 0..8 {
        out[i * 4] = (c.h[i] >> 24) as u8
        out[i * 4 + 1] = (c.h[i] >> 16) as u8
        out[i * 4 + 2] = (c.h[i] >> 8) as u8
        out[i * 4 + 3] = c.h[i] as u8
    }
    out
}

// ---- the key schedule ------------------------------------------------------------

// The Handshake Secret from the (EC)DHE shared secret, there being no PSK:
// HKDF-Extract(Derive-Secret(Early Secret, "derived", ""), ECDHE), with
// Early Secret = HKDF-Extract(0, 0).
pub fn handshake_secret(ecdhe: &[u8; 32]) -> [u8; 32] {
    let zeros: [u8; 32] = [0; 32]
    let early = hkdf_extract(&zeros, &zeros)
    let derived = derive_secret(&early, "derived", &EMPTY_HASH)
    hkdf_extract(&derived, ecdhe)
}

// The Master Secret: HKDF-Extract(Derive-Secret(Handshake Secret,
// "derived", ""), 0).
pub fn master_secret(hs: &[u8; 32]) -> [u8; 32] {
    let zeros: [u8; 32] = [0; 32]
    let derived = derive_secret(hs, "derived", &EMPTY_HASH)
    hkdf_extract(&derived, &zeros)
}

// A Finished's verify_data (§4.4.4): HMAC(finished_key, transcript hash),
// finished_key = HKDF-Expand-Label(base key, "finished", "", 32).
pub fn finished_data(base: &[u8; 32], th: &[u8; 32]) -> [u8; 32] {
    var fk: [u8; 32] = [0; 32]
    let empty: [u8; 0] = []
    let _ = hkdf_expand_label(base, "finished", &empty, &mut fk)
    hmac_sha256(&fk, th)
}

// A direction's key and IV from its traffic secret (§7.3), its sequence
// number back to 0.
pub fn set_keys(c: &mut Cipher, secret: &[u8; 32]) {
    let empty: [u8; 0] = []
    c.secret = secret
    let _ = hkdf_expand_label(secret, "key", &empty, &mut c.key)
    let _ = hkdf_expand_label(secret, "iv", &empty, &mut c.iv)
    c.seq = 0
    c.on = true
}

// The next traffic secret of a KeyUpdate (§7.2).
pub fn next_secret(secret: &[u8; 32]) -> [u8; 32] {
    var out: [u8; 32] = [0; 32]
    let empty: [u8; 0] = []
    let _ = hkdf_expand_label(secret, "traffic upd", &empty, &mut out)
    out
}

// ---- one record --------------------------------------------------------------------

// The per-record nonce (§5.3): the IV with the sequence number, as 64
// bits big endian, XORed into its last eight bytes.
fn nonce(c: &Cipher) -> [u8; 12] {
    var n = c.iv
    for i in 0..8 {
        n[11 - i] = n[11 - i] ^ (c.seq >> (i * 8) as u64) as u8
    }
    n
}

// Protects the record whose plaintext is buf[5..5 + n] and whose content
// type is ctype: the type goes after the plaintext, the header in front
// (application_data, legacy version 3.3, the length), the tag after the
// type. The record's length, 5 + n + 17.
pub fn seal(c: &mut Cipher, buf: &mut [u8], n: usize, ctype: u8) -> usize {
    buf[5 + n] = ctype
    let len = n + 1 + 16
    buf[0] = 23
    buf[1] = 3
    buf[2] = 3
    buf[3] = (len >> 8) as u8
    buf[4] = len as u8
    let nn = nonce(c)
    var hdr: [u8; 5] = [0; 5]
    for i in 0..5 {
        hdr[i] = buf[i]
    }
    let tag = aead_seal_in_place(&c.key, &nn, &hdr, &mut buf[5..5 + n + 1])
    for i in 0..16 {
        buf[5 + n + 1 + i] = tag[i]
    }
    c.seq = c.seq +% 1
    5 + len
}

// Opens the record buf[0..5 + len] (its header read): the plaintext stays
// in buf[5..], its length and content type come back, the padding
// stripped; None when the tag does not match or nothing but padding is
// left (a bad_record_mac, an unexpected_message).
pub fn open(c: &mut Cipher, buf: &mut [u8], len: usize) -> Option<(usize, u8)> {
    if len < 17 {
        return None
    }
    var hdr: [u8; 5] = [0; 5]
    for i in 0..5 {
        hdr[i] = buf[i]
    }
    var tag: [u8; 16] = [0; 16]
    for i in 0..16 {
        tag[i] = buf[5 + len - 16 + i]
    }
    let nn = nonce(c)
    if !aead_open_in_place(&c.key, &nn, &hdr, &mut buf[5..5 + len - 16], &tag) {
        return None
    }
    c.seq = c.seq +% 1
    var n = len - 16
    while n > 0 && buf[5 + n - 1] == 0 {
        n -= 1
    }
    if n == 0 {
        return None
    }
    Some((n - 1, buf[5 + n - 1]))
}
