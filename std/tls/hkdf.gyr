// std.tls: HMAC-SHA256 (RFC 2104), HKDF (RFC 5869) and TLS 1.3's
// HKDF-Expand-Label and Derive-Secret (RFC 8446 §7.1), over std.crypto's
// SHA-256 (its software, which finishes without a poll: the key
// schedule is plain functions, docs/tls.md §4).
use std.crypto.sha256

// Equality of two byte strings of one length in time that depends on the
// length alone: a MAC or a Finished is compared with it.
pub fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false
    }
    var diff: u8 = 0
    for i in 0..a.len() {
        diff = diff | (a[i] ^ b[i])
    }
    diff == 0
}

// SHA-256 of one byte string.
pub fn sha256_of(data: &[u8]) -> [u8; 32] { sha256.digest_of(data) }

// An HMAC-SHA256 under way: the inner hash, already fed the key's ipad,
// and the key's opad for the outer one.
pub struct Hmac {
    inner: sha256.Soft,
    opad: [u8; 64],
}

pub fn hmac_new(key: &[u8]) -> Hmac {
    var k: [u8; 64] = [0; 64]
    if key.len() > 64 {
        let d = sha256.digest_of(key)
        for i in 0..32 {
            k[i] = d[i]
        }
    } else {
        for i in 0..key.len() {
            k[i] = key[i]
        }
    }
    var h = Hmac { inner: sha256.new(), opad: [0; 64] }
    for i in 0..64 {
        h.opad[i] = k[i] ^ 0x5c
        k[i] = k[i] ^ 0x36
    }
    sha256.update(&mut h.inner, &k)
    h
}

pub fn hmac_update(h: &mut Hmac, data: &[u8]) { sha256.update(&mut h.inner, data) }

pub fn hmac_finish(h: &mut Hmac) -> [u8; 32] {
    let ih = sha256.finish(&mut h.inner)
    var outer = sha256.new()
    sha256.update(&mut outer, &h.opad)
    sha256.update(&mut outer, &ih)
    sha256.finish(&mut outer)
}

pub fn hmac_sha256(key: &[u8], msg: &[u8]) -> [u8; 32] {
    var h = hmac_new(key)
    hmac_update(&mut h, msg)
    hmac_finish(&mut h)
}

// HMAC of two byte strings one after the other.
pub fn hmac_sha256_2(key: &[u8], msg1: &[u8], msg2: &[u8]) -> [u8; 32] {
    var h = hmac_new(key)
    hmac_update(&mut h, msg1)
    hmac_update(&mut h, msg2)
    hmac_finish(&mut h)
}

// HKDF-Extract(salt, IKM) (RFC 5869 §2.2): an empty salt is 32 zeros.
pub fn hkdf_extract(salt: &[u8], ikm: &[u8]) -> [u8; 32] {
    if salt.len() == 0 {
        let zeros: [u8; 32] = [0; 32]
        return hmac_sha256(&zeros, ikm)
    }
    hmac_sha256(salt, ikm)
}

// HKDF-Expand(PRK, info, L) into out, L its length (RFC 5869 §2.3): false
// when L is above 255 hashes.
pub fn hkdf_expand(prk: &[u8; 32], info: &[u8], out: &mut [u8]) -> bool {
    if out.len() > 255 * 32 {
        return false
    }
    var t: [u8; 32] = [0; 32]
    var off: usize = 0
    var ctr: u8 = 1
    while off < out.len() {
        var h = hmac_new(prk)
        if ctr > 1 {
            hmac_update(&mut h, &t)
        }
        hmac_update(&mut h, info)
        let cb: [u8; 1] = [ctr]
        hmac_update(&mut h, &cb)
        t = hmac_finish(&mut h)
        var i: usize = 0
        while i < 32 && off < out.len() {
            out[off] = t[i]
            off += 1
            i += 1
        }
        ctr = ctr +% 1
    }
    true
}

// HKDF-Expand-Label(Secret, Label, Context, Length) (RFC 8446 §7.1): the
// info is the HkdfLabel struct, its length, "tls13 " and the label, and
// the context, each with its length byte. A label is at most 64 bytes
// here (TLS 1.3's are 12 at most) and a context at most 64 (a hash).
pub fn hkdf_expand_label(secret: &[u8; 32], label: &[u8], context: &[u8], out: &mut [u8]) -> bool {
    if out.len() > 65535 || label.len() > 64 || context.len() > 64 {
        return false
    }
    var info: [u8; 140] = [0; 140]
    info[0] = (out.len() >> 8) as u8
    info[1] = out.len() as u8
    info[2] = (6 + label.len()) as u8
    let prefix: [u8; 6] = "tls13 "
    for i in 0..6 {
        info[3 + i] = prefix[i]
    }
    var pos: usize = 9
    for i in 0..label.len() {
        info[pos] = label[i]
        pos += 1
    }
    info[pos] = context.len() as u8
    pos += 1
    for i in 0..context.len() {
        info[pos] = context[i]
        pos += 1
    }
    hkdf_expand(secret, &info[0..pos], out)
}

// Derive-Secret(Secret, Label, Messages) (RFC 8446 §7.1), given the
// transcript's hash.
pub fn derive_secret(secret: &[u8; 32], label: &[u8], transcript_hash: &[u8; 32]) -> [u8; 32] {
    var out: [u8; 32] = [0; 32]
    let _ = hkdf_expand_label(secret, label, transcript_hash, &mut out)
    out
}
