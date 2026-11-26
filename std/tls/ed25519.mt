// RFC 8032 Ed25519 digital signatures over twisted Edwards25519
// (-x^2 + y^2 = 1 + d*x^2*y^2 mod 2^255 - 19), with self-contained
// FIPS 180-4 SHA-512 and GF(2^255 - 19) arithmetic from x25519.mt.

// ---- SHA-512 (FIPS 180-4) ---------------------------------------------------

const S512_K: [u64; 80] in flash = [
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
    0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
    0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
    0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
    0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
    0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
    0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
    0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
    0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
    0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
    0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
    0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
    0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
    0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
]

struct Sha512 {
    h: [u64; 8],
    buf: [u8; 128],
    fill: usize,
    len: u64,
}

fn s512_rotr(x: u64, n: u8) -> u64 {
    (x >> (n & 63)) | (x << ((64 -% n) & 63))
}

fn s512_new() -> Sha512 {
    Sha512 {
        h: [
            0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
            0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
        ],
        buf: [0; 128],
        fill: 0,
        len: 0,
    }
}

fn s512_compress(h: &mut [u64; 8], block: &[u8; 128]) {
    var w: [u64; 16] = [0; 16]
    for i in 0..16 {
        let o = i * 8
        w[i] = ((block[o] as u64) << 56) |
            ((block[o + 1] as u64) << 48) |
            ((block[o + 2] as u64) << 40) |
            ((block[o + 3] as u64) << 32) |
            ((block[o + 4] as u64) << 24) |
            ((block[o + 5] as u64) << 16) |
            ((block[o + 6] as u64) << 8) |
            (block[o + 7] as u64)
    }
    var a = h[0]
    var b = h[1]
    var c = h[2]
    var d = h[3]
    var e = h[4]
    var f = h[5]
    var g = h[6]
    var hh = h[7]
    for i in 0..80 {
        if i >= 16 {
            let w15 = w[(i + 1) & 15]
            let w2 = w[(i + 14) & 15]
            let s0 = s512_rotr(w15, 1) ^ s512_rotr(w15, 8) ^ (w15 >> 7)
            let s1 = s512_rotr(w2, 19) ^ s512_rotr(w2, 61) ^ (w2 >> 6)
            w[i & 15] = w[i & 15] +% s0 +% w[(i + 9) & 15] +% s1
        }
        let e1 = s512_rotr(e, 14) ^ s512_rotr(e, 18) ^ s512_rotr(e, 41)
        let ch = (e & f) ^ (~e & g)
        let t1 = hh +% e1 +% ch +% S512_K[i] +% w[i & 15]
        let e0 = s512_rotr(a, 28) ^ s512_rotr(a, 34) ^ s512_rotr(a, 39)
        let maj = (a & b) ^ (a & c) ^ (b & c)
        let t2 = e0 +% maj
        hh = g
        g = f
        f = e
        e = d +% t1
        d = c
        c = b
        b = a
        a = t1 +% t2
    }
    h[0] = h[0] +% a
    h[1] = h[1] +% b
    h[2] = h[2] +% c
    h[3] = h[3] +% d
    h[4] = h[4] +% e
    h[5] = h[5] +% f
    h[6] = h[6] +% g
    h[7] = h[7] +% hh
}

fn s512_update(s: &mut Sha512, data: &[u8]) {
    for b in data {
        s.buf[s.fill] = b
        s.fill += 1
        if s.fill == 128 {
            let blk = s.buf
            s512_compress(&mut s.h, &blk)
            s.fill = 0
        }
    }
    s.len = s.len +% (data.len() as u64)
}

fn s512_finish(s: &mut Sha512) -> [u8; 64] {
    let bits = s.len << 3
    let one: [u8; 1] = [0x80]
    let zero: [u8; 1] = [0]
    s512_update(s, &one)
    while s.fill != 112 {
        s512_update(s, &zero)
    }
    let tail: [u8; 16] = [
        0, 0, 0, 0, 0, 0, 0, 0,
        (bits >> 56) as u8, (bits >> 48) as u8, (bits >> 40) as u8, (bits >> 32) as u8,
        (bits >> 24) as u8, (bits >> 16) as u8, (bits >> 8) as u8, bits as u8,
    ]
    s512_update(s, &tail)
    var out: [u8; 64] = [0; 64]
    for i in 0..8 {
        let v = s.h[i]
        out[i * 8] = (v >> 56) as u8
        out[i * 8 + 1] = (v >> 48) as u8
        out[i * 8 + 2] = (v >> 40) as u8
        out[i * 8 + 3] = (v >> 32) as u8
        out[i * 8 + 4] = (v >> 24) as u8
        out[i * 8 + 5] = (v >> 16) as u8
        out[i * 8 + 6] = (v >> 8) as u8
        out[i * 8 + 7] = v as u8
    }
    out
}

// SHA-512 of one slice.
pub fn sha512_of(data: &[u8]) -> [u8; 64] {
    var s = s512_new()
    s512_update(&mut s, data)
    s512_finish(&mut s)
}

// ---- Twisted Edwards25519 point arithmetic ----------------------------------

struct EdPoint {
    x: Fe25519,
    y: Fe25519,
    z: Fe25519,
    t: Fe25519,
}

fn ed_d() -> Fe25519 {
    Fe25519 {
        v: [
            0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
            0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203,
        ],
    }
}

fn ed_d2() -> Fe25519 {
    Fe25519 {
        v: [
            0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
            0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406,
        ],
    }
}

fn ed_sqrt_m1() -> Fe25519 {
    Fe25519 {
        v: [
            0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
            0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83,
        ],
    }
}

fn ed_identity() -> EdPoint {
    EdPoint { x: fe_zero(), y: fe_one(), z: fe_one(), t: fe_zero() }
}

fn ed_basepoint() -> EdPoint {
    let bx = Fe25519 {
        v: [
            0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
            0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169,
        ],
    }
    let by = Fe25519 {
        v: [
            0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
            0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
        ],
    }
    let bt = fe_mul(&bx, &by)
    EdPoint { x: bx, y: by, z: fe_one(), t: bt }
}

// Complete unified extended point addition (Hisil-Wong-Carter-Dawson).
fn ed_add(p: &EdPoint, q: &EdPoint) -> EdPoint {
    let d2 = ed_d2()
    let a = fe_mul(&fe_sub(&p.y, &p.x), &fe_sub(&q.y, &q.x))
    let b = fe_mul(&fe_add(&p.y, &p.x), &fe_add(&q.y, &q.x))
    let c = fe_mul(&fe_mul(&p.t, &q.t), &d2)
    let pzqz = fe_mul(&p.z, &q.z)
    let d = fe_add(&pzqz, &pzqz)
    let e = fe_sub(&b, &a)
    let f = fe_sub(&d, &c)
    let g = fe_add(&d, &c)
    let h = fe_add(&b, &a)
    EdPoint {
        x: fe_mul(&e, &f),
        y: fe_mul(&g, &h),
        z: fe_mul(&f, &g),
        t: fe_mul(&e, &h),
    }
}

fn ed_cswap(p: &mut EdPoint, q: &mut EdPoint, b: u8) {
    fe_sel(&mut p.x, &mut q.x, b)
    fe_sel(&mut p.y, &mut q.y, b)
    fe_sel(&mut p.z, &mut q.z, b)
    fe_sel(&mut p.t, &mut q.t, b)
}

fn ed_scalarmult(base: &EdPoint, scalar: &[u8; 32]) -> EdPoint {
    var p = ed_identity()
    var q = EdPoint { x: base.x, y: base.y, z: base.z, t: base.t }
    var i: i32 = 255
    while i >= 0 {
        let bit = (scalar[(i >> 3) as usize] >> ((i & 7) as u8)) & 1
        ed_cswap(&mut p, &mut q, bit)
        q = ed_add(&q, &p)
        p = ed_add(&p, &p)
        ed_cswap(&mut p, &mut q, bit)
        i -= 1
    }
    p
}

fn ed_pack(p: &EdPoint) -> [u8; 32] {
    let zi = fe_inv(&p.z)
    let x = fe_mul(&p.x, &zi)
    let y = fe_mul(&p.y, &zi)
    let xb = fe_to_bytes(&x)
    var out = fe_to_bytes(&y)
    out[31] = out[31] ^ ((xb[0] & 1) << 7)
    out
}

fn ed_fe_neq(a: &Fe25519, b: &Fe25519) -> bool {
    let ab = fe_to_bytes(a)
    let bb = fe_to_bytes(b)
    !ct_eq(&ab, &bb)
}

// Decodes a 32-byte compressed Edwards25519 point (RFC 8032 §5.1.3).
fn ed_unpack(s: &[u8; 32]) -> Option<EdPoint> {
    let sign = (s[31] >> 7) & 1
    let y = fe_from_bytes(s)
    // Reject non-canonical y >= 2^255 - 19.
    let y_canon = fe_to_bytes(&y)
    var s_no_sign: [u8; 32] = [0; 32]
    for i in 0..32 { s_no_sign[i] = s[i] }
    s_no_sign[31] = s_no_sign[31] & 0x7F
    if !ct_eq(&y_canon, &s_no_sign) { return None }

    let d = ed_d()
    let one = fe_one()
    let y2 = fe_sq(&y)
    let u = fe_sub(&y2, &one)
    let v = fe_add(&fe_mul(&d, &y2), &one)
    let v2 = fe_sq(&v)
    let v3 = fe_mul(&v2, &v)
    let v7 = fe_mul(&fe_sq(&v3), &v)
    let uv7 = fe_mul(&u, &v7)
    var x = fe_mul(&fe_mul(&u, &v3), &fe_pow22523(&uv7))

    let vx2 = fe_mul(&v, &fe_sq(&x))
    if ed_fe_neq(&vx2, &u) {
        let neg_u = fe_sub(&fe_zero(), &u)
        if ed_fe_neq(&vx2, &neg_u) { return None }
        x = fe_mul(&x, &ed_sqrt_m1())
    }
    let xb = fe_to_bytes(&x)
    // RFC 8032 §5.1.3: if x == 0 and sign == 1, decoding fails.
    var is_x_zero = true
    for i in 0..32 {
        if xb[i] != 0 { is_x_zero = false }
    }
    if is_x_zero && sign == 1 { return None }
    if (xb[0] & 1) != sign {
        x = fe_sub(&fe_zero(), &x)
    }
    let t = fe_mul(&x, &y)
    Some(EdPoint { x: x, y: y, z: fe_one(), t: t })
}

// ---- Scalar arithmetic mod L (order of Ed25519 basepoint) -------------------

const ED_L: [u8; 32] in flash = [
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
]

// Reduces a 64-byte little-endian integer modulo L (TweetNaCl modL).
fn ed_mod_l(x_in: &[i64; 64]) -> [u8; 32] {
    var x: [i64; 64] = [0; 64]
    for i in 0..64 { x[i] = x_in[i] }

    var i: i32 = 63
    while i >= 32 {
        var carry: i64 = 0
        let iu = i as usize
        var j = iu - 32
        while j < iu - 12 {
            x[j] += carry - 16 * x[iu] * (ED_L[j - (iu - 32)] as i64)
            carry = (x[j] + 128) >> 8
            x[j] -= carry * 256
            j += 1
        }
        x[j] += carry
        x[iu] = 0
        i -= 1
    }
    var carry: i64 = 0
    for j in 0..32 {
        x[j] += carry - (x[31] >> 4) * (ED_L[j] as i64)
        carry = x[j] >> 8
        x[j] = x[j] & 255
    }
    for j in 0..32 {
        x[j] -= carry * (ED_L[j] as i64)
    }
    var out: [u8; 32] = [0; 32]
    for j in 0..32 {
        x[j + 1] += x[j] >> 8
        out[j] = (x[j] & 255) as u8
    }
    out
}

fn ed_reduce64(h: &[u8; 64]) -> [u8; 32] {
    var x: [i64; 64] = [0; 64]
    for i in 0..64 { x[i] = h[i] as i64 }
    ed_mod_l(&x)
}

// Returns true iff 32-byte little-endian scalar s < L (canonical RFC 8032 check).
fn ed_scalar_is_canonical(s: &[u8; 32]) -> bool {
    var i: i32 = 31
    while i >= 0 {
        let iu = i as usize
        if s[iu] < ED_L[iu] { return true }
        if s[iu] > ED_L[iu] { return false }
        i -= 1
    }
    false
}

// ---- Public RFC 8032 Ed25519 API --------------------------------------------

// Derives the 32-byte Ed25519 public key from a 32-byte private seed.
pub fn ed25519_public_key(seed: &[u8; 32]) -> [u8; 32] {
    var h = s512_new()
    s512_update(&mut h, seed)
    let d = s512_finish(&mut h)
    var a: [u8; 32] = [0; 32]
    for i in 0..32 { a[i] = d[i] }
    a[0] = a[0] & 248
    a[31] = (a[31] & 63) | 64
    let bp = ed_basepoint()
    let pk = ed_scalarmult(&bp, &a)
    ed_pack(&pk)
}

// Signs `msg` with a 32-byte Ed25519 private seed (RFC 8032 §5.1.6).
pub fn ed25519_sign(seed: &[u8; 32], msg: &[u8]) -> [u8; 64] {
    var hs = s512_new()
    s512_update(&mut hs, seed)
    let az = s512_finish(&mut hs)
    var a: [u8; 32] = [0; 32]
    for i in 0..32 { a[i] = az[i] }
    a[0] = a[0] & 248
    a[31] = (a[31] & 63) | 64
    let bp = ed_basepoint()
    let pk_pt = ed_scalarmult(&bp, &a)
    let pk = ed_pack(&pk_pt)

    // r = SHA512(az[32..64] || msg) mod L
    var hr = s512_new()
    s512_update(&mut hr, &az[32..64])
    s512_update(&mut hr, msg)
    let r_hash = s512_finish(&mut hr)
    let r = ed_reduce64(&r_hash)
    let r_pt = ed_scalarmult(&bp, &r)
    let r_enc = ed_pack(&r_pt)

    // k = SHA512(R || A || msg) mod L
    var hk = s512_new()
    s512_update(&mut hk, &r_enc)
    s512_update(&mut hk, &pk)
    s512_update(&mut hk, msg)
    let k_hash = s512_finish(&mut hk)
    let k = ed_reduce64(&k_hash)

    // S = (r + k * a) mod L
    var x: [i64; 64] = [0; 64]
    for i in 0..32 { x[i] = r[i] as i64 }
    for i in 0..32 {
        for j in 0..32 {
            x[i + j] += (k[i] as i64) * (a[j] as i64)
        }
    }
    let s = ed_mod_l(&x)

    var sig: [u8; 64] = [0; 64]
    for i in 0..32 {
        sig[i] = r_enc[i]
        sig[32 + i] = s[i]
    }
    sig
}

// Verifies an RFC 8032 Ed25519 signature over `msg` against `pub_key`.
pub fn ed25519_verify(pub_key: &[u8; 32], msg: &[u8], sig: &[u8; 64]) -> bool {
    var r_bytes: [u8; 32] = [0; 32]
    var s_bytes: [u8; 32] = [0; 32]
    for i in 0..32 {
        r_bytes[i] = sig[i]
        s_bytes[i] = sig[32 + i]
    }
    if !ed_scalar_is_canonical(&s_bytes) { return false }

    let a_pt = match ed_unpack(pub_key) {
        Some(pt) => pt,
        None => return false,
    }
    let r_pt = match ed_unpack(&r_bytes) {
        Some(pt) => pt,
        None => return false,
    }

    // k = SHA512(R || A || msg) mod L
    var hk = s512_new()
    s512_update(&mut hk, &r_bytes)
    s512_update(&mut hk, pub_key)
    s512_update(&mut hk, msg)
    let k_hash = s512_finish(&mut hk)
    let k = ed_reduce64(&k_hash)

    // Check [S]B == R + [k]A
    let bp = ed_basepoint()
    let lhs = ed_scalarmult(&bp, &s_bytes)
    let ka = ed_scalarmult(&a_pt, &k)
    let rhs = ed_add(&r_pt, &ka)

    let lhs_enc = ed_pack(&lhs)
    let rhs_enc = ed_pack(&rhs)
    ct_eq(&lhs_enc, &rhs_enc)
}
