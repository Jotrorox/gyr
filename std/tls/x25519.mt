// RFC 7748 X25519 Montgomery ladder scalar multiplication over
// GF(2^255 - 19), plus shared GF(2^255 - 19) field arithmetic
// (16 x 16-bit limbs, constant-time) reused by Ed25519.

// Element of GF(2^255 - 19) in 16 signed 64-bit limbs (radix 2^16).
pub struct Fe25519 {
    v: [i64; 16],
}

pub fn fe_zero() -> Fe25519 {
    Fe25519 { v: [0; 16] }
}

pub fn fe_one() -> Fe25519 {
    var f = fe_zero()
    f.v[0] = 1
    f
}

pub fn fe_from_bytes(b: &[u8; 32]) -> Fe25519 {
    var f = fe_zero()
    for i in 0..16 {
        f.v[i] = (b[2 * i] as i64) | ((b[2 * i + 1] as i64) << 8)
    }
    // Clear bit 255 as required by RFC 7748 §5.
    f.v[15] = f.v[15] & 0x7FFF
    f
}

fn fe_carry(f: &mut Fe25519) {
    for i in 0..16 {
        f.v[i] += 65536
        let c = f.v[i] >> 16
        if i < 15 {
            f.v[i + 1] += c - 1
        } else {
            f.v[0] += (c - 1) * 38
        }
        f.v[i] -= c << 16
    }
}

fn fe_sel(p: &mut Fe25519, q: &mut Fe25519, b: u8) {
    let c: i64 = 0 -% (b as i64)
    for i in 0..16 {
        let t = c & (p.v[i] ^ q.v[i])
        p.v[i] = p.v[i] ^ t
        q.v[i] = q.v[i] ^ t
    }
}

fn fe_copy(a: &Fe25519) -> Fe25519 {
    Fe25519 { v: a.v }
}

// Canonical reduction mod 2^255 - 19 to 32 little-endian bytes (constant time).
pub fn fe_to_bytes(inp: &Fe25519) -> [u8; 32] {
    var t = fe_copy(inp)
    fe_carry(&mut t)
    fe_carry(&mut t)
    fe_carry(&mut t)
    var m = fe_zero()
    for _ in 0..2 {
        m.v[0] = t.v[0] - 0xFFED
        for i in 1..15 {
            m.v[i] = t.v[i] - 0xFFFF - ((m.v[i - 1] >> 16) & 1)
            m.v[i - 1] = m.v[i - 1] & 0xFFFF
        }
        m.v[15] = t.v[15] - 0x7FFF - ((m.v[14] >> 16) & 1)
        let b = ((m.v[15] >> 16) & 1) as u8
        m.v[14] = m.v[14] & 0xFFFF
        fe_sel(&mut t, &mut m, 1 - b)
    }
    var out: [u8; 32] = [0; 32]
    for i in 0..16 {
        out[2 * i] = (t.v[i] & 0xFF) as u8
        out[2 * i + 1] = ((t.v[i] >> 8) & 0xFF) as u8
    }
    out
}

pub fn fe_add(a: &Fe25519, b: &Fe25519) -> Fe25519 {
    var r = fe_zero()
    for i in 0..16 { r.v[i] = a.v[i] + b.v[i] }
    r
}

pub fn fe_sub(a: &Fe25519, b: &Fe25519) -> Fe25519 {
    var r = fe_zero()
    for i in 0..16 { r.v[i] = a.v[i] - b.v[i] }
    r
}

pub fn fe_mul(a: &Fe25519, b: &Fe25519) -> Fe25519 {
    var t: [i64; 31] = [0; 31]
    for i in 0..16 {
        for j in 0..16 {
            t[i + j] += a.v[i] * b.v[j]
        }
    }
    for i in 0..15 {
        t[i] += 38 * t[i + 16]
    }
    var r = fe_zero()
    for i in 0..16 { r.v[i] = t[i] }
    fe_carry(&mut r)
    fe_carry(&mut r)
    r
}

pub fn fe_sq(a: &Fe25519) -> Fe25519 {
    fe_mul(a, a)
}

// Multiplicative inverse in GF(2^255 - 19): a^(p - 2) = a^(2^255 - 21).
pub fn fe_inv(a: &Fe25519) -> Fe25519 {
    var c = fe_copy(a)
    var i: i32 = 253
    while i >= 0 {
        c = fe_sq(&c)
        if i != 2 && i != 4 {
            c = fe_mul(&c, a)
        }
        i -= 1
    }
    c
}

// Computes a^((p - 5) / 8) = a^(2^252 - 3) for Ed25519 point decompression.
pub fn fe_pow22523(a: &Fe25519) -> Fe25519 {
    var c = fe_copy(a)
    var i: i32 = 250
    while i >= 0 {
        c = fe_sq(&c)
        if i != 1 {
            c = fe_mul(&c, a)
        }
        i -= 1
    }
    c
}

// RFC 7748 §5 X25519 scalar multiplication: returns scalar * u_coord.
pub fn x25519(scalar: &[u8; 32], u_coord: &[u8; 32]) -> [u8; 32] {
    var k: [u8; 32] = [0; 32]
    for i in 0..32 { k[i] = scalar[i] }
    k[0] = k[0] & 248
    k[31] = (k[31] & 127) | 64

    let x1 = fe_from_bytes(u_coord)
    var x2 = fe_one()
    var z2 = fe_zero()
    var x3 = x1
    var z3 = fe_one()
    var a24 = fe_zero()
    a24.v[0] = 0xDB41
    a24.v[1] = 1 // 121665 = 0x1DB41

    var swap: u8 = 0
    var pos: i32 = 254
    while pos >= 0 {
        let byte_idx = (pos >> 3) as usize
        let bit_idx = (pos & 7) as u8
        let kt = (k[byte_idx] >> bit_idx) & 1
        swap = swap ^ kt
        fe_sel(&mut x2, &mut x3, swap)
        fe_sel(&mut z2, &mut z3, swap)
        swap = kt

        let a = fe_add(&x2, &z2)
        let aa = fe_sq(&a)
        let b = fe_sub(&x2, &z2)
        let bb = fe_sq(&b)
        let e = fe_sub(&aa, &bb)
        let c = fe_add(&x3, &z3)
        let d = fe_sub(&x3, &z3)
        let da = fe_mul(&d, &a)
        let cb = fe_mul(&c, &b)
        let t1 = fe_add(&da, &cb)
        let t2 = fe_sub(&da, &cb)
        x3 = fe_sq(&t1)
        let t2sq = fe_sq(&t2)
        z3 = fe_mul(&x1, &t2sq)
        x2 = fe_mul(&aa, &bb)
        let ea24 = fe_mul(&a24, &e)
        let aaea24 = fe_add(&aa, &ea24)
        z2 = fe_mul(&e, &aaea24)

        pos -= 1
    }
    fe_sel(&mut x2, &mut x3, swap)
    fe_sel(&mut z2, &mut z3, swap)

    let z2inv = fe_inv(&z2)
    let res = fe_mul(&x2, &z2inv)
    fe_to_bytes(&res)
}

// X25519 basepoint multiplication (u = 9) to derive a public key.
pub fn x25519_base(scalar: &[u8; 32]) -> [u8; 32] {
    var base: [u8; 32] = [0; 32]
    base[0] = 9
    x25519(scalar, &base)
}

// Constant-time all-zero shared secret check (RFC 7748 §6.1).
pub fn x25519_is_zero(secret: &[u8; 32]) -> bool {
    var acc: u8 = 0
    for i in 0..32 { acc = acc | secret[i] }
    acc == 0
}
