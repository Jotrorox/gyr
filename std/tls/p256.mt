// FIPS 186-4 / SEC 1 NIST P-256 (secp256r1) elliptic curve arithmetic
// and ECDSA-SHA256 signing & verification (for browser-trusted TLS 1.3
// certificates, signature scheme ecdsa_secp256r1_sha256 = 0x0403).
use crypto.sha256

// 256-bit unsigned integer in 8 little-endian 32-bit limbs.
struct U256 {
    w: [u32; 8],
}

fn u256_zero() -> U256 { U256 { w: [0; 8] } }

fn u256_one() -> U256 {
    var r = u256_zero()
    r.w[0] = 1
    r
}

// Prime modulus p = 2^256 - 2^224 + 2^192 + 2^96 - 1.
fn p256_p() -> U256 {
    U256 {
        w: [
            0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF, 0x0000_0000,
            0x0000_0000, 0x0000_0000, 0x0000_0001, 0xFFFF_FFFF,
        ],
    }
}

// Group order n.
fn p256_n() -> U256 {
    U256 {
        w: [
            0xFC63_2551, 0xF3B9_CAC2, 0xA717_9E84, 0xBCE6_FAAD,
            0xFFFF_FFFF, 0xFFFF_FFFF, 0x0000_0000, 0xFFFF_FFFF,
        ],
    }
}

// Curve parameter b (y^2 = x^3 - 3x + b mod p).
fn p256_b() -> U256 {
    U256 {
        w: [
            0x27D2_604B, 0x3BCE_3C3E, 0xCC53_B0F6, 0x651D_06B0,
            0x7698_86BC, 0xB3EB_BD55, 0xAA3A_93E7, 0x5AC6_35D8,
        ],
    }
}

// Generator Gx, Gy.
fn p256_gx() -> U256 {
    U256 {
        w: [
            0xD898_C296, 0xF4A1_3945, 0x2DEB_33A0, 0x7703_7D81,
            0x63A4_40F2, 0xF8BC_E6E5, 0xE12C_4247, 0x6B17_D1F2,
        ],
    }
}

fn p256_gy() -> U256 {
    U256 {
        w: [
            0x37BF_51F5, 0xCBB6_4068, 0x6B31_5ECE, 0x2BCE_3357,
            0x7C0F_9E16, 0x8EE7_EB4A, 0xFE1A_7F9B, 0x4FE3_42E2,
        ],
    }
}

fn u256_is_zero(a: &U256) -> bool {
    var acc: u32 = 0
    for i in 0..8 { acc = acc | a.w[i] }
    acc == 0
}

fn u256_cmp(a: &U256, b: &U256) -> i8 {
    var i: i32 = 7
    while i >= 0 {
        let iu = i as usize
        if a.w[iu] < b.w[iu] { return -1 }
        if a.w[iu] > b.w[iu] { return 1 }
        i -= 1
    }
    0
}

fn u256_from_be(b: &[u8]) -> U256 {
    var r = u256_zero()
    for i in 0..8 {
        let o = (7 - i) * 4
        r.w[i] = ((b[o] as u32) << 24) |
            ((b[o + 1] as u32) << 16) |
            ((b[o + 2] as u32) << 8) |
            (b[o + 3] as u32)
    }
    r
}

fn u256_to_be(a: &U256, out: &mut [u8], off: usize) {
    for i in 0..8 {
        let v = a.w[7 - i]
        let o = off + i * 4
        out[o] = (v >> 24) as u8
        out[o + 1] = (v >> 16) as u8
        out[o + 2] = (v >> 8) as u8
        out[o + 3] = v as u8
    }
}

// Returns (a + b, carry).
fn u256_add_raw(a: &U256, b: &U256) -> (U256, u32) {
    var r = u256_zero()
    var carry: u64 = 0
    for i in 0..8 {
        let s = (a.w[i] as u64) + (b.w[i] as u64) + carry
        r.w[i] = s as u32
        carry = s >> 32
    }
    (r, carry as u32)
}

// Returns (a - b, borrow).
fn u256_sub_raw(a: &U256, b: &U256) -> (U256, u32) {
    var r = u256_zero()
    var borrow: u64 = 0
    for i in 0..8 {
        let av = a.w[i] as u64
        let bv = (b.w[i] as u64) + borrow
        if av >= bv {
            r.w[i] = (av - bv) as u32
            borrow = 0
        } else {
            r.w[i] = ((1 << 32) + av - bv) as u32
            borrow = 1
        }
    }
    (r, borrow as u32)
}

fn u256_add_mod(a: &U256, b: &U256, m: &U256) -> U256 {
    let (sum, carry) = u256_add_raw(a, b)
    if carry != 0 || u256_cmp(&sum, m) >= 0 {
        let (sub, _) = u256_sub_raw(&sum, m)
        sub
    } else {
        sum
    }
}

fn u256_sub_mod(a: &U256, b: &U256, m: &U256) -> U256 {
    let (diff, borrow) = u256_sub_raw(a, b)
    if borrow != 0 {
        let (fixed, _) = u256_add_raw(&diff, m)
        fixed
    } else {
        diff
    }
}

// ---- Field arithmetic mod p (Solinas reduction, FIPS 186-4 §D.2.3) ----------

fn fp_add(a: &U256, b: &U256) -> U256 {
    let p = p256_p()
    u256_add_mod(a, b, &p)
}

fn fp_sub(a: &U256, b: &U256) -> U256 {
    let p = p256_p()
    u256_sub_mod(a, b, &p)
}

fn fp_mul(a: &U256, b: &U256) -> U256 {
    var c: [u32; 16] = [0; 16]
    for i in 0..8 {
        var carry: u64 = 0
        let ai = a.w[i] as u64
        for j in 0..8 {
            let prod = ai * (b.w[j] as u64) + (c[i + j] as u64) + carry
            c[i + j] = prod as u32
            carry = prod >> 32
        }
        c[i + 8] = carry as u32
    }

    // FIPS 186-4 §D.2.3 exact P-256 Solinas reduction in signed 64-bit limbs.
    var w: [i64; 16] = [0; 16]
    for i in 0..16 { w[i] = c[i] as i64 }

    var acc: [i64; 8] = [
        w[0] + w[8] + w[9] - w[11] - w[12] - w[13] - w[14],
        w[1] + w[9] + w[10] - w[12] - w[13] - w[14] - w[15],
        w[2] + w[10] + w[11] - w[13] - w[14] - w[15],
        w[3] + 2 * w[11] + 2 * w[12] + w[13] - w[15] - w[8] - w[9],
        w[4] + 2 * w[12] + 2 * w[13] + w[14] - w[9] - w[10],
        w[5] + 2 * w[13] + 2 * w[14] + w[15] - w[10] - w[11],
        w[6] + w[13] + 3 * w[14] + 2 * w[15] - w[8] - w[9],
        w[7] + w[8] + 3 * w[15] - w[10] - w[11] - w[12] - w[13],
    ]

    var carry: i64 = 0
    for i in 0..8 {
        let t = acc[i] + carry
        acc[i] = t & 0xFFFF_FFFF
        carry = t >> 32
    }

    var res = u256_zero()
    for i in 0..8 { res.w[i] = acc[i] as u32 }
    let p = p256_p()
    while carry > 0 {
        let (sub, b2) = u256_sub_raw(&res, &p)
        res = sub
        carry -= b2 as i64
    }
    while carry < 0 {
        let (add, c2) = u256_add_raw(&res, &p)
        res = add
        carry += c2 as i64
    }
    while u256_cmp(&res, &p) >= 0 {
        let (sub, _) = u256_sub_raw(&res, &p)
        res = sub
    }
    res
}

fn fp_sq(a: &U256) -> U256 { fp_mul(a, a) }

fn fp_pow(base: &U256, exp: &U256) -> U256 {
    var r = u256_one()
    var b = U256 { w: base.w }
    for i in 0..8 {
        let word = exp.w[i]
        for bit in 0..32 {
            if ((word >> bit) & 1) != 0 {
                r = fp_mul(&r, &b)
            }
            b = fp_sq(&b)
        }
    }
    r
}

// Multiplicative inverse mod p via Fermat's little theorem: a^(p - 2) mod p.
fn fp_inv(a: &U256) -> U256 {
    let p_minus_2 = U256 {
        w: [
            0xFFFF_FFFD, 0xFFFF_FFFF, 0xFFFF_FFFF, 0x0000_0000,
            0x0000_0000, 0x0000_0000, 0x0000_0001, 0xFFFF_FFFF,
        ],
    }
    fp_pow(a, &p_minus_2)
}

// ---- Scalar arithmetic mod n ------------------------------------------------

fn fn_mul(a: &U256, b: &U256) -> U256 {
    let n = p256_n()
    var r = u256_zero()
    var i: i32 = 7
    while i >= 0 {
        let word = b.w[i as usize]
        var bit: i32 = 31
        while bit >= 0 {
            r = u256_add_mod(&r, &r, &n)
            if ((word >> (bit as u32)) & 1) != 0 {
                r = u256_add_mod(&r, a, &n)
            }
            bit -= 1
        }
        i -= 1
    }
    r
}

fn fn_inv(a: &U256) -> U256 {
    let n_minus_2 = U256 {
        w: [
            0xFC63_254F, 0xF3B9_CAC2, 0xA717_9E84, 0xBCE6_FAAD,
            0xFFFF_FFFF, 0xFFFF_FFFF, 0x0000_0000, 0xFFFF_FFFF,
        ],
    }
    var r = u256_one()
    var b = U256 { w: a.w }
    for i in 0..8 {
        let word = n_minus_2.w[i]
        for bit in 0..32 {
            if ((word >> bit) & 1) != 0 {
                r = fn_mul(&r, &b)
            }
            b = fn_mul(&b, &b)
        }
    }
    r
}

// ---- Jacobian point arithmetic on P-256 (a = -3) ----------------------------

struct JacPoint {
    x: U256,
    y: U256,
    z: U256,
    inf: bool,
}

fn jac_inf() -> JacPoint {
    JacPoint { x: u256_zero(), y: u256_one(), z: u256_zero(), inf: true }
}

fn jac_from_affine(x: U256, y: U256) -> JacPoint {
    JacPoint { x: x, y: y, z: u256_one(), inf: false }
}

fn jac_double(p: &JacPoint) -> JacPoint {
    if p.inf || u256_is_zero(&p.y) { return jac_inf() }
    let delta = fp_sq(&p.z)
    let gamma = fp_sq(&p.y)
    let beta = fp_mul(&p.x, &gamma)
    let t1 = fp_sub(&p.x, &delta)
    let t2 = fp_add(&p.x, &delta)
    let t3 = fp_mul(&t1, &t2)
    let alpha = fp_add(&fp_add(&t3, &t3), &t3) // 3 * (X - Z^2) * (X + Z^2)
    let b4 = fp_add(&fp_add(&beta, &beta), &fp_add(&beta, &beta))
    let b8 = fp_add(&b4, &b4)
    let x3 = fp_sub(&fp_sq(&alpha), &b8)
    let yz = fp_mul(&p.y, &p.z)
    let z3 = fp_add(&yz, &yz)
    let g2 = fp_sq(&gamma)
    let g4 = fp_add(&g2, &g2)
    let g8 = fp_add(&g4, &g4)
    let y3 = fp_sub(&fp_mul(&alpha, &fp_sub(&b4, &x3)), &g8)
    JacPoint { x: x3, y: y3, z: z3, inf: false }
}

fn jac_add(p: &JacPoint, q: &JacPoint) -> JacPoint {
    if p.inf { return JacPoint { x: q.x, y: q.y, z: q.z, inf: q.inf } }
    if q.inf { return JacPoint { x: p.x, y: p.y, z: p.z, inf: p.inf } }
    let z1z1 = fp_sq(&p.z)
    let z2z2 = fp_sq(&q.z)
    let u1 = fp_mul(&p.x, &z2z2)
    let u2 = fp_mul(&q.x, &z1z1)
    let s1 = fp_mul(&p.y, &fp_mul(&q.z, &z2z2))
    let s2 = fp_mul(&q.y, &fp_mul(&p.z, &z1z1))
    let h = fp_sub(&u2, &u1)
    let r = fp_sub(&s2, &s1)
    if u256_is_zero(&h) {
        if u256_is_zero(&r) {
            return jac_double(p)
        }
        return jac_inf()
    }
    let hh = fp_sq(&h)
    let hhh = fp_mul(&h, &hh)
    let v = fp_mul(&u1, &hh)
    let x3 = fp_sub(&fp_sub(&fp_sq(&r), &hhh), &fp_add(&v, &v))
    let y3 = fp_sub(&fp_mul(&r, &fp_sub(&v, &x3)), &fp_mul(&s1, &hhh))
    let z3 = fp_mul(&fp_mul(&p.z, &q.z), &h)
    JacPoint { x: x3, y: y3, z: z3, inf: false }
}

fn jac_scalarmult(base: &JacPoint, k: &U256) -> JacPoint {
    var acc = jac_inf()
    var i: i32 = 7
    while i >= 0 {
        let word = k.w[i as usize]
        var bit: i32 = 31
        while bit >= 0 {
            acc = jac_double(&acc)
            if ((word >> (bit as u32)) & 1) != 0 {
                acc = jac_add(&acc, base)
            }
            bit -= 1
        }
        i -= 1
    }
    acc
}

fn jac_to_affine(p: &JacPoint) -> Option<(U256, U256)> {
    if p.inf || u256_is_zero(&p.z) { return None }
    let zi = fp_inv(&p.z)
    let zi2 = fp_sq(&zi)
    let zi3 = fp_mul(&zi2, &zi)
    Some((fp_mul(&p.x, &zi2), fp_mul(&p.y, &zi3)))
}

fn p256_on_curve(x: &U256, y: &U256) -> bool {
    let p = p256_p()
    if u256_cmp(x, &p) >= 0 || u256_cmp(y, &p) >= 0 { return false }
    let lhs = fp_sq(y)
    let x3 = fp_mul(&fp_sq(x), x)
    let x3_m3x = fp_sub(&fp_sub(&fp_sub(&x3, x), x), x)
    let b = p256_b()
    let rhs = fp_add(&x3_m3x, &b)
    u256_cmp(&lhs, &rhs) == 0
}

fn p256_decode_pub(pub_key: &[u8]) -> Option<JacPoint> {
    if pub_key.len() != 65 || pub_key[0] != 0x04 { return None }
    let x = u256_from_be(&pub_key[1..33])
    let y = u256_from_be(&pub_key[33..65])
    if !p256_on_curve(&x, &y) { return None }
    Some(jac_from_affine(x, y))
}

// ---- ASN.1 DER ECDSA signature helpers --------------------------------------

fn p256_parse_der_int(der: &[u8], off: usize) -> Option<(U256, usize)> {
    if off + 2 > der.len() || der[off] != 0x02 { return None }
    let len = der[off + 1] as usize
    if len == 0 || off + 2 + len > der.len() { return None }
    var start = off + 2
    var rem = len
    // Reject negative integers and non-minimal leading zeros.
    if (der[start] & 0x80) != 0 { return None }
    if rem > 1 && der[start] == 0 {
        if (der[start + 1] & 0x80) == 0 { return None }
        start += 1
        rem -= 1
    }
    if rem > 32 { return None }
    var buf: [u8; 32] = [0; 32]
    let pad = 32 - rem
    var i: usize = 0
    while i < rem {
        buf[pad + i] = der[start + i]
        i += 1
    }
    Some((u256_from_be(&buf), off + 2 + len))
}

fn p256_parse_der_sig(sig_der: &[u8]) -> Option<(U256, U256)> {
    if sig_der.len() < 8 || sig_der[0] != 0x30 { return None }
    let seq_len = sig_der[1] as usize
    if 2 + seq_len != sig_der.len() { return None }
    let (r, next1) = match p256_parse_der_int(sig_der, 2) {
        Some(v) => v,
        None => return None,
    }
    let (s, next2) = match p256_parse_der_int(sig_der, next1) {
        Some(v) => v,
        None => return None,
    }
    if next2 != sig_der.len() { return None }
    Some((r, s))
}

fn p256_write_der_int(val: &[u8; 32], out: &mut [u8], off: usize) -> usize {
    var start: usize = 0
    while start < 31 && val[start] == 0 { start += 1 }
    let need_zero = (val[start] & 0x80) != 0
    let body_len = (32 - start) + (if need_zero { 1 } else { 0 })
    out[off] = 0x02
    out[off + 1] = body_len as u8
    var pos = off + 2
    if need_zero {
        out[pos] = 0
        pos += 1
    }
    var i = start
    while i < 32 {
        out[pos] = val[i]
        pos += 1
        i += 1
    }
    pos
}

// ---- Public P-256 ECDSA API -------------------------------------------------

// Derives the 65-byte uncompressed SEC1 public key (0x04 || X || Y) from a
// 32-byte big-endian private scalar d (1 <= d < n).
pub fn p256_public_key(priv_key: &[u8; 32]) -> Option<[u8; 65]> {
    let d = u256_from_be(priv_key)
    let n = p256_n()
    if u256_is_zero(&d) || u256_cmp(&d, &n) >= 0 { return None }
    let g = jac_from_affine(p256_gx(), p256_gy())
    let q = jac_scalarmult(&g, &d)
    let (qx, qy) = match jac_to_affine(&q) {
        Some(p) => p,
        None => return None,
    }
    var out: [u8; 65] = [0; 65]
    out[0] = 0x04
    u256_to_be(&qx, &mut out, 1)
    u256_to_be(&qy, &mut out, 33)
    Some(out)
}

// Verifies raw (r, s) ECDSA signature over pre-hashed 32-byte digest.
pub fn p256_ecdsa_verify_hash(
    pub_key: &[u8],
    hash: &[u8; 32],
    r_bytes: &[u8; 32],
    s_bytes: &[u8; 32],
) -> bool {
    let r = u256_from_be(r_bytes)
    let s = u256_from_be(s_bytes)
    p256_verify_rs(pub_key, hash, &r, &s)
}

fn p256_verify_rs(pub_key: &[u8], hash: &[u8; 32], r: &U256, s: &U256) -> bool {
    let n = p256_n()
    if u256_is_zero(r) || u256_cmp(r, &n) >= 0 { return false }
    if u256_is_zero(s) || u256_cmp(s, &n) >= 0 { return false }
    let q_pt = match p256_decode_pub(pub_key) {
        Some(pt) => pt,
        None => return false,
    }
    var z = u256_from_be(hash)
    if u256_cmp(&z, &n) >= 0 {
        let (sub, _) = u256_sub_raw(&z, &n)
        z = sub
    }
    let w = fn_inv(s)
    let u1 = fn_mul(&z, &w)
    let u2 = fn_mul(r, &w)
    let g = jac_from_affine(p256_gx(), p256_gy())
    let p1 = jac_scalarmult(&g, &u1)
    let p2 = jac_scalarmult(&q_pt, &u2)
    let sum = jac_add(&p1, &p2)
    let (mut_x, _) = match jac_to_affine(&sum) {
        Some(pt) => pt,
        None => return false,
    }
    var x_mod_n = mut_x
    if u256_cmp(&x_mod_n, &n) >= 0 {
        let (sub, _) = u256_sub_raw(&x_mod_n, &n)
        x_mod_n = sub
    }
    u256_cmp(&x_mod_n, r) == 0
}

// Verifies an ASN.1 DER ECDSA-SHA256 signature over `msg`.
pub fn p256_ecdsa_verify(pub_key: &[u8], msg: &[u8], sig_der: &[u8]) -> bool {
    let (r, s) = match p256_parse_der_sig(sig_der) {
        Some(pair) => pair,
        None => return false,
    }
    let hash = sha256.digest_of(msg)
    p256_verify_rs(pub_key, &hash, &r, &s)
}

// Signs a 32-byte digest with private key `priv_key` and caller-supplied
// secret nonce `k_nonce` (1 <= k < n), writing big-endian (r, s).
pub fn p256_ecdsa_sign_hash(
    priv_key: &[u8; 32],
    hash: &[u8; 32],
    k_nonce: &[u8; 32],
    out_r: &mut [u8; 32],
    out_s: &mut [u8; 32],
) -> bool {
    let n = p256_n()
    let d = u256_from_be(priv_key)
    let k = u256_from_be(k_nonce)
    if u256_is_zero(&d) || u256_cmp(&d, &n) >= 0 { return false }
    if u256_is_zero(&k) || u256_cmp(&k, &n) >= 0 { return false }

    let g = jac_from_affine(p256_gx(), p256_gy())
    let kp = jac_scalarmult(&g, &k)
    let (rx, _) = match jac_to_affine(&kp) {
        Some(pt) => pt,
        None => return false,
    }
    var r = rx
    if u256_cmp(&r, &n) >= 0 {
        let (sub, _) = u256_sub_raw(&r, &n)
        r = sub
    }
    if u256_is_zero(&r) { return false }

    var z = u256_from_be(hash)
    if u256_cmp(&z, &n) >= 0 {
        let (sub, _) = u256_sub_raw(&z, &n)
        z = sub
    }
    let rd = fn_mul(&r, &d)
    let z_plus_rd = u256_add_mod(&z, &rd, &n)
    let k_inv = fn_inv(&k)
    let s = fn_mul(&k_inv, &z_plus_rd)
    if u256_is_zero(&s) { return false }

    u256_to_be(&r, out_r, 0)
    u256_to_be(&s, out_s, 0)
    true
}

// Signs `msg` with ECDSA-SHA256, encoding the signature as ASN.1 DER
// `SEQUENCE { INTEGER r, INTEGER s }` into `out_der` (needs at most 72 bytes).
pub fn p256_ecdsa_sign_der(
    priv_key: &[u8; 32],
    msg: &[u8],
    k_nonce: &[u8; 32],
    out_der: &mut [u8],
) -> Option<usize> {
    if out_der.len() < 72 { return None }
    let hash = sha256.digest_of(msg)
    var rb: [u8; 32] = [0; 32]
    var sb: [u8; 32] = [0; 32]
    if !p256_ecdsa_sign_hash(priv_key, &hash, k_nonce, &mut rb, &mut sb) {
        return None
    }
    var tmp: [u8; 72] = [0; 72]
    let p1 = p256_write_der_int(&rb, &mut tmp, 2)
    let p2 = p256_write_der_int(&sb, &mut tmp, p1)
    tmp[0] = 0x30
    tmp[1] = (p2 - 2) as u8
    var i: usize = 0
    while i < p2 {
        out_der[i] = tmp[i]
        i += 1
    }
    Some(p2)
}
