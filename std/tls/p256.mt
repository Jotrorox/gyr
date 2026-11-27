// std.tls: NIST P-256 (FIPS 186-4 D.1.2.3, SEC 2 secp256r1) and ECDSA
// with SHA-256 (FIPS 186-4 §6; TLS 1.3's ecdsa_secp256r1_sha256, 0x0403),
// signing with RFC 6979's deterministic nonce. docs/tls.md §6 says what
// is constant-time and what is not.
//
// Numbers are eight 32-bit limbs, the least significant first. Arithmetic
// modulo p (coordinates) and modulo n (scalars) is one Montgomery
// multiplication (CIOS, R = 2^256) with the modulus as an argument; its
// last subtraction, and every addition and subtraction, choose with masks,
// never with a branch on a value. Points are projective (X:Y:Z), added by
// Renes, Costello and Batina's complete formula for a = -3 (2016,
// Algorithm 4), which also doubles and takes the identity (0:1:0)
// without a case of its own. A scalar multiplication is a 4-bit fixed
// window over a table read whole for each digit.

pub struct P256Point {
    x: [u32; 8],
    y: [u32; 8],
    z: [u32; 8],
}

// The prime p = 2^256 - 2^224 + 2^192 + 2^96 - 1 and the order n.
const P: [u32; 8] = [0xffffffff, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0xffffffff]
const N: [u32; 8] = [0xfc632551, 0xf3b9cac2, 0xa7179e84, 0xbce6faad, 0xffffffff, 0xffffffff, 0x00000000, 0xffffffff]
// -m^-1 mod 2^32 of each (p's low word is all ones: 1).
const P0: u32 = 1
const N0: u32 = 0xee00bc4f
// R^2 mod m: what takes a number into Montgomery form.
const RR_P: [u32; 8] = [0x00000003, 0x00000000, 0xffffffff, 0xfffffffb, 0xfffffffe, 0xffffffff, 0xfffffffd, 0x00000004]
const RR_N: [u32; 8] = [0xbe79eea2, 0x83244c95, 0x49bd6fa6, 0x4699799c, 0x2b6bec59, 0x2845b239, 0xf3d95620, 0x66e12d94]
// 1, b and the generator in Montgomery form modulo p (R mod p, b·R, Gx·R,
// Gy·R, worked out once from SEC 2's values).
const ONE_M: [u32; 8] = [0x00000001, 0x00000000, 0x00000000, 0xffffffff, 0xffffffff, 0xffffffff, 0xfffffffe, 0x00000000]
const B_M: [u32; 8] = [0x29c4bddf, 0xd89cdf62, 0x78843090, 0xacf005cd, 0xf7212ed6, 0xe5a220ab, 0x04874834, 0xdc30061d]
const GX_M: [u32; 8] = [0x18a9143c, 0x79e730d4, 0x5fedb601, 0x75ba95fc, 0x77622510, 0x79fb732b, 0xa53755c6, 0x18905f76]
const GY_M: [u32; 8] = [0xce95560a, 0xddf25357, 0xba19e45c, 0x8b4ab8e4, 0xdd21f325, 0xd2e88688, 0x25885d85, 0x8571ff18]
// p - 2 and n - 2, Fermat's exponents of the inverse.
const P_2: [u32; 8] = [0xfffffffd, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0xffffffff]
const N_2: [u32; 8] = [0xfc63254f, 0xf3b9cac2, 0xa7179e84, 0xbce6faad, 0xffffffff, 0xffffffff, 0x00000000, 0xffffffff]

// ---- numbers ------------------------------------------------------------------

// a·b·R^-1 mod m, for a, b < m. CIOS: a row of a·b, then the multiple of
// m that clears the low word, shifted out; t < 2m at the end, and the
// subtraction of m is kept or not by a mask.
fn mont_mul(a: &[u32; 8], b: &[u32; 8], m: &[u32; 8], m0: u32) -> [u32; 8] {
    var t: [u32; 10] = [0; 10]
    for i in 0..8 {
        var c: u64 = 0
        let ai = a[i] as u64
        for j in 0..8 {
            let s = ai *% (b[j] as u64) +% (t[j] as u64) +% c
            t[j] = s as u32
            c = s >> 32
        }
        let s8 = (t[8] as u64) +% c
        t[8] = s8 as u32
        t[9] = (s8 >> 32) as u32
        let q = (t[0] *% m0) as u64
        var s = q *% (m[0] as u64) +% (t[0] as u64)
        c = s >> 32
        for j in 1..8 {
            s = q *% (m[j] as u64) +% (t[j] as u64) +% c
            t[j - 1] = s as u32
            c = s >> 32
        }
        s = (t[8] as u64) +% c
        t[7] = s as u32
        t[8] = t[9] +% (s >> 32) as u32
    }
    var r: [u32; 8] = [0; 8]
    var borrow: u64 = 0
    for j in 0..8 {
        let d = (t[j] as u64) -% (m[j] as u64) -% borrow
        r[j] = d as u32
        borrow = (d >> 32) & 1
    }
    // t - m is negative only when the borrow is not paid by t's ninth word
    let keep = 0 -% ((borrow as u32) & (t[8] ^ 1))
    for j in 0..8 {
        r[j] = (t[j] & keep) | (r[j] & ~keep)
    }
    r
}

// a + b mod m, for a, b < m.
fn mod_add(a: &[u32; 8], b: &[u32; 8], m: &[u32; 8]) -> [u32; 8] {
    var s: [u32; 8] = [0; 8]
    var c: u64 = 0
    for j in 0..8 {
        let v = (a[j] as u64) +% (b[j] as u64) +% c
        s[j] = v as u32
        c = v >> 32
    }
    var r: [u32; 8] = [0; 8]
    var borrow: u64 = 0
    for j in 0..8 {
        let d = (s[j] as u64) -% (m[j] as u64) -% borrow
        r[j] = d as u32
        borrow = (d >> 32) & 1
    }
    let keep = 0 -% ((borrow as u32) & ((c as u32) ^ 1))
    for j in 0..8 {
        r[j] = (s[j] & keep) | (r[j] & ~keep)
    }
    r
}

// a - b mod m, for a, b < m.
fn mod_sub(a: &[u32; 8], b: &[u32; 8], m: &[u32; 8]) -> [u32; 8] {
    var r: [u32; 8] = [0; 8]
    var borrow: u64 = 0
    for j in 0..8 {
        let d = (a[j] as u64) -% (b[j] as u64) -% borrow
        r[j] = d as u32
        borrow = (d >> 32) & 1
    }
    let add = 0 -% (borrow as u32)
    var c: u64 = 0
    for j in 0..8 {
        let v = (r[j] as u64) +% ((m[j] & add) as u64) +% c
        r[j] = v as u32
        c = v >> 32
    }
    r
}

// a mod m for any a below 2^256 and m above 2^255: at most one m off.
fn reduce_once(a: &[u32; 8], m: &[u32; 8]) -> [u32; 8] {
    var r: [u32; 8] = [0; 8]
    var borrow: u64 = 0
    for j in 0..8 {
        let d = (a[j] as u64) -% (m[j] as u64) -% borrow
        r[j] = d as u32
        borrow = (d >> 32) & 1
    }
    let keep = 0 -% (borrow as u32)
    for j in 0..8 {
        r[j] = (a[j] & keep) | (r[j] & ~keep)
    }
    r
}

// a < m, in time that does not depend on a.
fn less_than(a: &[u32; 8], m: &[u32; 8]) -> bool {
    var borrow: u64 = 0
    for j in 0..8 {
        let d = (a[j] as u64) -% (m[j] as u64) -% borrow
        borrow = (d >> 32) & 1
    }
    borrow == 1
}

fn is_zero(a: &[u32; 8]) -> bool {
    var acc: u32 = 0
    for j in 0..8 {
        acc = acc | a[j]
    }
    acc == 0
}

// a^e·R^(1-e) in Montgomery form, e public: Fermat's inverse with e = m - 2.
fn mont_pow(a: &[u32; 8], e: &[u32; 8], m: &[u32; 8], m0: u32, one: &[u32; 8]) -> [u32; 8] {
    var r: [u32; 8] = one
    var i: usize = 256
    while i > 0 {
        i -= 1
        r = mont_mul(&r, &r, m, m0)
        if ((e[i >> 5] >> ((i & 31) as u32)) & 1) == 1 {
            r = mont_mul(&r, a, m, m0)
        }
    }
    r
}

fn from_be(b: &[u8]) -> [u32; 8] {
    var r: [u32; 8] = [0; 8]
    for i in 0..8 {
        let o = (7 - i) * 4
        r[i] = (b[o] as u32) << 24 | (b[o + 1] as u32) << 16 | (b[o + 2] as u32) << 8 | b[o + 3] as u32
    }
    r
}

fn to_be(a: &[u32; 8], out: &mut [u8]) {
    for i in 0..8 {
        let v = a[7 - i]
        out[i * 4] = (v >> 24) as u8
        out[i * 4 + 1] = (v >> 16) as u8
        out[i * 4 + 2] = (v >> 8) as u8
        out[i * 4 + 3] = v as u8
    }
}

// Coordinates in Montgomery form modulo p.
fn fmul(a: &[u32; 8], b: &[u32; 8]) -> [u32; 8] { mont_mul(a, b, &P, P0) }
fn fadd(a: &[u32; 8], b: &[u32; 8]) -> [u32; 8] { mod_add(a, b, &P) }
fn fsub(a: &[u32; 8], b: &[u32; 8]) -> [u32; 8] { mod_sub(a, b, &P) }
fn fto(a: &[u32; 8]) -> [u32; 8] { mont_mul(a, &RR_P, &P, P0) }
fn ffrom(a: &[u32; 8]) -> [u32; 8] {
    let one: [u32; 8] = [1, 0, 0, 0, 0, 0, 0, 0]
    mont_mul(a, &one, &P, P0)
}

// a·b mod n of plain numbers below n: (a·b·R^-1)·R²·R^-1.
fn nmul(a: &[u32; 8], b: &[u32; 8]) -> [u32; 8] {
    let t = mont_mul(a, b, &N, N0)
    mont_mul(&t, &RR_N, &N, N0)
}

// a^-1 mod n of a plain number below n.
fn ninv(a: &[u32; 8]) -> [u32; 8] {
    let am = mont_mul(a, &RR_N, &N, N0)
    let one = mont_mul(&[1, 0, 0, 0, 0, 0, 0, 0], &RR_N, &N, N0)
    let r = mont_pow(&am, &N_2, &N, N0, &one)
    mont_mul(&r, &[1, 0, 0, 0, 0, 0, 0, 0], &N, N0)
}

// ---- points ---------------------------------------------------------------------

fn identity() -> P256Point { P256Point { x: [0; 8], y: ONE_M, z: [0; 8] } }

fn generator() -> P256Point { P256Point { x: GX_M, y: GY_M, z: ONE_M } }

// P + Q, complete (Renes, Costello, Batina 2016, Algorithm 4, a = -3).
fn padd(p: &P256Point, q: &P256Point) -> P256Point {
    var t0 = fmul(&p.x, &q.x)
    var t1 = fmul(&p.y, &q.y)
    var t2 = fmul(&p.z, &q.z)
    var t3 = fadd(&p.x, &p.y)
    var t4 = fadd(&q.x, &q.y)
    t3 = fmul(&t3, &t4)
    t4 = fadd(&t0, &t1)
    t3 = fsub(&t3, &t4)
    t4 = fadd(&p.y, &p.z)
    var x3 = fadd(&q.y, &q.z)
    t4 = fmul(&t4, &x3)
    x3 = fadd(&t1, &t2)
    t4 = fsub(&t4, &x3)
    x3 = fadd(&p.x, &p.z)
    var y3 = fadd(&q.x, &q.z)
    x3 = fmul(&x3, &y3)
    y3 = fadd(&t0, &t2)
    y3 = fsub(&x3, &y3)
    var z3 = fmul(&B_M, &t2)
    x3 = fsub(&y3, &z3)
    z3 = fadd(&x3, &x3)
    x3 = fadd(&x3, &z3)
    z3 = fsub(&t1, &x3)
    x3 = fadd(&t1, &x3)
    y3 = fmul(&B_M, &y3)
    t1 = fadd(&t2, &t2)
    t2 = fadd(&t1, &t2)
    y3 = fsub(&y3, &t2)
    y3 = fsub(&y3, &t0)
    t1 = fadd(&y3, &y3)
    y3 = fadd(&t1, &y3)
    t1 = fadd(&t0, &t0)
    t0 = fadd(&t1, &t0)
    t0 = fsub(&t0, &t2)
    t1 = fmul(&t4, &y3)
    t2 = fmul(&t0, &y3)
    y3 = fmul(&x3, &z3)
    y3 = fadd(&y3, &t2)
    x3 = fmul(&t3, &x3)
    x3 = fsub(&x3, &t1)
    z3 = fmul(&t4, &z3)
    t1 = fmul(&t3, &t0)
    z3 = fadd(&z3, &t1)
    P256Point { x: x3, y: y3, z: z3 }
}

// table[d] when d is the digit, every entry read: the index is a secret.
fn pick(table: &[P256Point; 16], d: u32) -> P256Point {
    var r = identity()
    for i in 0..16 {
        let m = 0 -% ((((i as u32) ^ d) -% 1) >> 31)
        for j in 0..8 {
            r.x[j] = r.x[j] | (table[i].x[j] & m)
            r.y[j] = (r.y[j] & ~m) | (table[i].y[j] & m)
            r.z[j] = r.z[j] | (table[i].z[j] & m)
        }
    }
    r
}

// k·P for a 256-bit k, four bits a step from the top, in time that does
// not depend on k.
fn pmul(p: &P256Point, k: &[u32; 8]) -> P256Point {
    var table: [P256Point; 16] = [identity(); 16]
    table[1] = p
    for i in 2..16 {
        table[i] = padd(&table[i - 1], p)
    }
    var r = identity()
    var w: usize = 64
    while w > 0 {
        w -= 1
        for _ in 0..4 {
            r = padd(&r, &r)
        }
        let d = (k[w >> 3] >> ((w & 7) * 4) as u32) & 15
        let t = pick(&table, d)
        r = padd(&r, &t)
    }
    r
}

// The affine x and y of a point, plain numbers; None for the identity.
fn to_affine(p: &P256Point) -> Option<([u32; 8], [u32; 8])> {
    if is_zero(&p.z) {
        return None
    }
    let zi = mont_pow(&p.z, &P_2, &P, P0, &ONE_M)
    let x = fmul(&p.x, &zi)
    let y = fmul(&p.y, &zi)
    Some((ffrom(&x), ffrom(&y)))
}

// The point of an uncompressed SEC 1 public key (0x04, X, Y), checked:
// both coordinates below p and on the curve y² = x³ - 3x + b.
fn decode_point(key: &[u8]) -> Option<P256Point> {
    if key.len() != 65 || key[0] != 4 {
        return None
    }
    let x = from_be(&key[1..33])
    let y = from_be(&key[33..65])
    if !less_than(&x, &P) || !less_than(&y, &P) {
        return None
    }
    let xm = fto(&x)
    let ym = fto(&y)
    let y2 = fmul(&ym, &ym)
    let x3 = fmul(&fmul(&xm, &xm), &xm)
    let tx = fadd(&fadd(&xm, &xm), &xm)
    let rhs = fadd(&fsub(&x3, &tx), &B_M)
    let d = fsub(&y2, &rhs)
    if !is_zero(&d) {
        return None
    }
    Some(P256Point { x: xm, y: ym, z: ONE_M })
}

// ---- keys and signatures --------------------------------------------------------

// The uncompressed public key (65 bytes) of a private key d, 1 <= d < n;
// None for a d outside that range.
pub fn p256_public_key(secret: &[u8; 32]) -> Option<[u8; 65]> {
    let d = from_be(secret)
    if is_zero(&d) || !less_than(&d, &N) {
        return None
    }
    let q = pmul(&generator(), &d)
    match to_affine(&q) {
        Some((x, y)) => {
            var out: [u8; 65] = [0; 65]
            out[0] = 4
            to_be(&x, &mut out[1..33])
            to_be(&y, &mut out[33..65])
            Some(out)
        }
        None => None,
    }
}

// The shared x coordinate of ECDH (SEC 1 §3.3.1): d·Q, for a checked Q.
pub fn p256_ecdh(secret: &[u8; 32], public: &[u8]) -> Option<[u8; 32]> {
    let q = match decode_point(public) {
        Some(q) => q,
        None => return None,
    }
    let d = from_be(secret)
    if is_zero(&d) || !less_than(&d, &N) {
        return None
    }
    match to_affine(&pmul(&q, &d)) {
        Some((x, _)) => {
            var out: [u8; 32] = [0; 32]
            to_be(&x, &mut out)
            Some(out)
        }
        None => None,
    }
}

// Verifies the signature (r, s) of a SHA-256 digest under an uncompressed
// public key (FIPS 186-4 §6.4.2). Nothing here is secret: it may branch.
pub fn p256_verify_rs(public: &[u8], digest: &[u8; 32], r: &[u32; 8], s: &[u32; 8]) -> bool {
    if is_zero(r) || is_zero(s) || !less_than(r, &N) || !less_than(s, &N) {
        return false
    }
    let q = match decode_point(public) {
        Some(q) => q,
        None => return false,
    }
    let e = reduce_once(&from_be(digest), &N)
    let w = ninv(s)
    let u1 = nmul(&e, &w)
    let u2 = nmul(r, &w)
    let a = pmul(&generator(), &u1)
    let b = pmul(&q, &u2)
    match to_affine(&padd(&a, &b)) {
        Some((x, _)) => {
            let v = reduce_once(&x, &N)
            var diff: u32 = 0
            for j in 0..8 {
                diff = diff | (v[j] ^ r[j])
            }
            diff == 0
        }
        None => false,
    }
}

// The same for a signature as TLS and X.509 carry it, a DER
// Ecdsa-Sig-Value (SEQUENCE of two INTEGERs, RFC 3279 §2.2.3), read
// strictly: minimal lengths and integers, nothing after it.
pub fn p256_verify_der(public: &[u8], digest: &[u8; 32], sig: &[u8]) -> bool {
    let seq = match der_read(sig, 0) {
        Some(t) => t,
        None => return false,
    }
    if seq.tag != 0x30 || seq.end != sig.len() {
        return false
    }
    var r: [u32; 8] = [0; 8]
    var s: [u32; 8] = [0; 8]
    let rt = match der_read(sig, seq.start) {
        Some(t) => t,
        None => return false,
    }
    if rt.end > seq.end || !der_uint256(sig, &rt, &mut r) {
        return false
    }
    let st = match der_read(sig, rt.end) {
        Some(t) => t,
        None => return false,
    }
    if st.end != seq.end || !der_uint256(sig, &st, &mut s) {
        return false
    }
    p256_verify_rs(public, digest, &r, &s)
}

// A DER INTEGER that is positive, minimal and below 2^256, into out.
fn der_uint256(d: &[u8], t: &DerTlv, out: &mut [u32; 8]) -> bool {
    if t.tag != 0x02 || t.len == 0 {
        return false
    }
    var a = t.start
    if (d[a] & 0x80) != 0 {
        return false   // negative
    }
    if d[a] == 0 {
        if t.len > 1 && (d[a + 1] & 0x80) == 0 {
            return false   // a zero byte that is not needed
        }
        a += 1
    }
    let n = t.end - a
    if n > 32 {
        return false
    }
    var buf: [u8; 32] = [0; 32]
    for i in 0..n {
        buf[32 - n + i] = d[a + i]
    }
    out = from_be(&buf)
    true
}

// RFC 6979's nonce for a private key x and a digest h (§3.2 with
// HMAC-SHA256, qlen = 256): the first candidate in [1, n), and the next
// one each time `skip` asks for one more (r or s came out zero).
fn rfc6979_k(x: &[u8; 32], h: &[u8; 32], skip: u32) -> [u32; 8] {
    var hb: [u8; 32] = [0; 32]
    to_be(&reduce_once(&from_be(h), &N), &mut hb)
    var v: [u8; 32] = [1; 32]
    var k: [u8; 32] = [0; 32]
    let zero: [u8; 1] = [0]
    let one: [u8; 1] = [1]
    for round in 0..2 {
        var m = hmac_new(&k)
        hmac_update(&mut m, &v)
        hmac_update(&mut m, if round == 0 { &zero } else { &one })
        hmac_update(&mut m, x)
        hmac_update(&mut m, &hb)
        k = hmac_finish(&mut m)
        v = hmac_sha256(&k, &v)
    }
    var left = skip
    loop {
        v = hmac_sha256(&k, &v)
        let cand = from_be(&v)
        if !is_zero(&cand) && less_than(&cand, &N) {
            if left == 0 {
                return cand
            }
            left -= 1
        }
        k = hmac_sha256_2(&k, &v, &zero)
        v = hmac_sha256(&k, &v)
    }
}

// Signs a SHA-256 digest (FIPS 186-4 §6.4.1): (r, s) as 64 bytes, big
// endian; None for a private key outside [1, n).
pub fn p256_sign(secret: &[u8; 32], digest: &[u8; 32]) -> Option<[u8; 64]> {
    let d = from_be(secret)
    if is_zero(&d) || !less_than(&d, &N) {
        return None
    }
    let e = reduce_once(&from_be(digest), &N)
    var skip: u32 = 0
    loop {
        let k = rfc6979_k(secret, digest, skip)
        skip += 1
        let (x, _) = match to_affine(&pmul(&generator(), &k)) {
            Some(xy) => xy,
            None => continue,
        }
        let r = reduce_once(&x, &N)
        if is_zero(&r) {
            continue
        }
        // s = k^-1 (e + r·d) mod n
        let s = nmul(&ninv(&k), &mod_add(&e, &nmul(&r, &d), &N))
        if is_zero(&s) {
            continue
        }
        var out: [u8; 64] = [0; 64]
        to_be(&r, &mut out[0..32])
        to_be(&s, &mut out[32..64])
        return Some(out)
    }
}

// The signature as DER, into out (72 bytes at most); its length.
pub fn p256_sig_der(rs: &[u8; 64], out: &mut [u8; 72]) -> usize {
    var n: usize = 2
    for h in 0..2 {
        let v = &rs[h * 32..h * 32 + 32]
        var a: usize = 0
        while a < 31 && v[a] == 0 {
            a += 1
        }
        let pad: usize = if (v[a] & 0x80) != 0 { 1 } else { 0 }
        out[n] = 0x02
        out[n + 1] = (32 - a + pad) as u8
        n += 2
        if pad == 1 {
            out[n] = 0
            n += 1
        }
        for i in a..32 {
            out[n] = v[i]
            n += 1
        }
    }
    out[0] = 0x30
    out[1] = (n - 2) as u8
    n
}
