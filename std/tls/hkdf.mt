// RFC 5869 HMAC-SHA256 / HKDF and RFC 8446 §7.1 TLS 1.3 HKDF-Expand-Label
// and Derive-Secret, reusing std.crypto.sha256.
use crypto.sha256

// Constant-time byte-slice equality.
pub fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var diff: u8 = 0
    var i: usize = 0
    while i < a.len() {
        diff = diff | (a[i] ^ b[i])
        i += 1
    }
    diff == 0
}

// SHA-256 of the empty byte string (RFC 8446 §7.1).
pub fn sha256_empty() -> [u8; 32] {
    [
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
        0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
        0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55,
    ]
}

fn hmac_prepare_key(key: &[u8]) -> [u8; 64] {
    var kblock: [u8; 64] = [0; 64]
    if key.len() > 64 {
        let h = sha256.digest_of(key)
        for i in 0..32 { kblock[i] = h[i] }
    } else {
        var i: usize = 0
        while i < key.len() {
            kblock[i] = key[i]
            i += 1
        }
    }
    kblock
}

// RFC 2104 HMAC-SHA256 over a single message slice.
pub fn hmac_sha256(key: &[u8], msg: &[u8]) -> [u8; 32] {
    let empty: [u8; 0] = []
    hmac_sha256_2(key, msg, &empty)
}

// RFC 2104 HMAC-SHA256 over two concatenated message slices.
pub fn hmac_sha256_2(key: &[u8], msg1: &[u8], msg2: &[u8]) -> [u8; 32] {
    let kb = hmac_prepare_key(key)
    var ipad: [u8; 64] = [0; 64]
    var opad: [u8; 64] = [0; 64]
    for i in 0..64 {
        ipad[i] = kb[i] ^ 0x36
        opad[i] = kb[i] ^ 0x5c
    }
    var inner = sha256.new()
    sha256.update(&mut inner, &ipad)
    sha256.update(&mut inner, msg1)
    sha256.update(&mut inner, msg2)
    let ih = sha256.finish(&mut inner)

    var outer = sha256.new()
    sha256.update(&mut outer, &opad)
    sha256.update(&mut outer, &ih)
    sha256.finish(&mut outer)
}

// RFC 5869 §2.2 HKDF-Extract(salt, IKM) -> PRK.
pub fn hkdf_extract(salt: &[u8], ikm: &[u8]) -> [u8; 32] {
    if salt.len() == 0 {
        let zeros: [u8; 32] = [0; 32]
        return hmac_sha256(&zeros, ikm)
    }
    hmac_sha256(salt, ikm)
}

// RFC 5869 §2.3 HKDF-Expand(PRK, info, L). Returns false if out.len() > 255 * 32.
pub fn hkdf_expand(prk: &[u8; 32], info: &[u8], out: &mut [u8]) -> bool {
    if out.len() > 255 * 32 { return false }
    if out.len() == 0 { return true }
    let kb = hmac_prepare_key(prk)
    var ipad: [u8; 64] = [0; 64]
    var opad: [u8; 64] = [0; 64]
    for i in 0..64 {
        ipad[i] = kb[i] ^ 0x36
        opad[i] = kb[i] ^ 0x5c
    }
    var t: [u8; 32] = [0; 32]
    var has_t = false
    var off: usize = 0
    var ctr: u8 = 1
    while off < out.len() {
        var inner = sha256.new()
        sha256.update(&mut inner, &ipad)
        if has_t {
            sha256.update(&mut inner, &t)
        }
        sha256.update(&mut inner, info)
        let cb: [u8; 1] = [ctr]
        sha256.update(&mut inner, &cb)
        let ih = sha256.finish(&mut inner)

        var outer = sha256.new()
        sha256.update(&mut outer, &opad)
        sha256.update(&mut outer, &ih)
        t = sha256.finish(&mut outer)
        has_t = true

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

// RFC 8446 §7.1 HKDF-Expand-Label(Secret, Label, Context, Length):
//   struct {
//       uint16 length = Length;
//       opaque label<7..255> = "tls13 " + Label;
//       opaque context<0..255> = Context;
//   } HkdfLabel;
pub fn hkdf_expand_label(
    secret: &[u8; 32],
    label: &[u8],
    context: &[u8],
    out: &mut [u8],
) -> bool {
    if out.len() > 65535 || label.len() + 6 > 255 || context.len() > 255 {
        return false
    }
    var info: [u8; 520] = [0; 520]
    var pos: usize = 0
    let olen = out.len() as u16
    info[pos] = (olen >> 8) as u8
    info[pos + 1] = olen as u8
    pos += 2
    let full_label_len = 6 + label.len()
    info[pos] = full_label_len as u8
    pos += 1
    let prefix = "tls13 "
    var i: usize = 0
    while i < 6 {
        info[pos] = prefix[i]
        pos += 1
        i += 1
    }
    i = 0
    while i < label.len() {
        info[pos] = label[i]
        pos += 1
        i += 1
    }
    info[pos] = context.len() as u8
    pos += 1
    i = 0
    while i < context.len() {
        info[pos] = context[i]
        pos += 1
        i += 1
    }
    hkdf_expand(secret, &info[0..pos], out)
}

// RFC 8446 §7.1 Derive-Secret(Secret, Label, Transcript-Hash) -> [u8; 32].
pub fn derive_secret(
    secret: &[u8; 32],
    label: &[u8],
    transcript_hash: &[u8; 32],
) -> [u8; 32] {
    var out: [u8; 32] = [0; 32]
    let _ = hkdf_expand_label(secret, label, transcript_hash, &mut out)
    out
}
