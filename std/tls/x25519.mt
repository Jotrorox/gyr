// std.tls: X25519 (RFC 7748 §5) and the field GF(2^255 - 19) under it and
// under Ed25519 (ed25519.mt).
//
// A field element is eight 32-bit limbs in Montgomery form (x·2^256 mod
// p), always below p, and the arithmetic is p256.mt's: one Montgomery
// multiplication (CIOS) with the modulus as an argument, additions and
// subtractions that choose with masks. So nothing branches on a value or
// indexes by one, and on a 32-bit part a multiplication is 128 products
// of words (the 16-limb i64 form it replaces took about 25 times the
// cycles on the ESP32-C3, docs/tls.md §11).

pub struct Fe25519 {
    v: [u32; 8],
}

// p = 2^255 - 19, -p^-1 mod 2^32, 2^512 mod p, 2^256 mod p (one), a24 =
// 121665 in Montgomery form, and the exponents p - 2 (the inverse) and
// (p - 5) / 8 (the square root's).
const P25519: [u32; 8] = [0xffffffed, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0x7fffffff]
const P25519_0: u32 = 0x286bca1b
const RR25519: [u32; 8] = [0x000005a4, 0, 0, 0, 0, 0, 0, 0]
const ONE25519: [u32; 8] = [0x00000026, 0, 0, 0, 0, 0, 0, 0]
const A24: [u32; 8] = [0x00468ba6, 0, 0, 0, 0, 0, 0, 0]
const P25519_2: [u32; 8] = [0xffffffeb, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0x7fffffff]
const P25519_58: [u32; 8] = [0xfffffffd, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0x0fffffff]

pub fn fe_zero() -> Fe25519 { Fe25519 { v: [0; 8] } }

pub fn fe_one() -> Fe25519 { Fe25519 { v: ONE25519 } }

// An element from Montgomery-form limbs (ed25519.mt's constants).
fn fe_raw(v: [u32; 8]) -> Fe25519 { Fe25519 { v: v } }

// 32 bytes, little endian, the top bit cleared (RFC 7748 §5); a value of
// p or more is taken modulo p.
pub fn fe_from_bytes(b: &[u8; 32]) -> Fe25519 {
    var x: [u32; 8] = [0; 8]
    for i in 0..8 {
        x[i] = b[i * 4] as u32 | (b[i * 4 + 1] as u32) << 8 | (b[i * 4 + 2] as u32) << 16 | (b[i * 4 + 3] as u32) << 24
    }
    x[7] = x[7] & 0x7fffffff
    let r = reduce_once(&x, &P25519)
    Fe25519 { v: mont_mul(&r, &RR25519, &P25519, P25519_0) }
}

// The canonical 32 bytes, little endian.
pub fn fe_to_bytes(a: &Fe25519) -> [u8; 32] {
    let one: [u32; 8] = [1, 0, 0, 0, 0, 0, 0, 0]
    let x = mont_mul(&a.v, &one, &P25519, P25519_0)
    var out: [u8; 32] = [0; 32]
    for i in 0..8 {
        out[i * 4] = x[i] as u8
        out[i * 4 + 1] = (x[i] >> 8) as u8
        out[i * 4 + 2] = (x[i] >> 16) as u8
        out[i * 4 + 3] = (x[i] >> 24) as u8
    }
    out
}

pub fn fe_add(a: &Fe25519, b: &Fe25519) -> Fe25519 { Fe25519 { v: mod_add(&a.v, &b.v, &P25519) } }

pub fn fe_sub(a: &Fe25519, b: &Fe25519) -> Fe25519 { Fe25519 { v: mod_sub(&a.v, &b.v, &P25519) } }

pub fn fe_mul(a: &Fe25519, b: &Fe25519) -> Fe25519 { Fe25519 { v: mont_mul(&a.v, &b.v, &P25519, P25519_0) } }

pub fn fe_sq(a: &Fe25519) -> Fe25519 { fe_mul(a, a) }

// a^(p - 2): the inverse (0 for 0).
pub fn fe_inv(a: &Fe25519) -> Fe25519 { Fe25519 { v: mont_pow(&a.v, &P25519_2, &P25519, P25519_0, &ONE25519) } }

// a^((p - 5) / 8), for Ed25519's square root (RFC 8032 §5.1.3).
pub fn fe_pow22523(a: &Fe25519) -> Fe25519 { Fe25519 { v: mont_pow(&a.v, &P25519_58, &P25519, P25519_0, &ONE25519) } }

// Swaps p and q when b is 1, by a mask (b is 0 or 1).
fn fe_sel(p: &mut Fe25519, q: &mut Fe25519, b: u8) {
    let m = 0 -% (b as u32)
    for i in 0..8 {
        let t = m & (p.v[i] ^ q.v[i])
        p.v[i] = p.v[i] ^ t
        q.v[i] = q.v[i] ^ t
    }
}

fn fe_copy(a: &Fe25519) -> Fe25519 { Fe25519 { v: a.v } }

// X25519(k, u) (RFC 7748 §5): the Montgomery ladder over the clamped
// scalar, one masked swap a bit.
pub fn x25519(scalar: &[u8; 32], u_coord: &[u8; 32]) -> [u8; 32] {
    var k: [u8; 32] = [0; 32]
    for i in 0..32 {
        k[i] = scalar[i]
    }
    k[0] = k[0] & 248
    k[31] = (k[31] & 127) | 64
    let x1 = fe_from_bytes(u_coord)
    var x2 = fe_one()
    var z2 = fe_zero()
    var x3 = fe_copy(&x1)
    var z3 = fe_one()
    let a24 = fe_raw(A24)
    var swap: u8 = 0
    var pos: usize = 255
    while pos > 0 {
        pos -= 1
        let kt = (k[pos >> 3] >> (pos & 7) as u8) & 1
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
        x3 = fe_sq(&fe_add(&da, &cb))
        z3 = fe_mul(&x1, &fe_sq(&fe_sub(&da, &cb)))
        x2 = fe_mul(&aa, &bb)
        z2 = fe_mul(&e, &fe_add(&aa, &fe_mul(&a24, &e)))
    }
    fe_sel(&mut x2, &mut x3, swap)
    fe_sel(&mut z2, &mut z3, swap)
    fe_to_bytes(&fe_mul(&x2, &fe_inv(&z2)))
}

// The public key of a private one: X25519(k, 9).
pub fn x25519_base(scalar: &[u8; 32]) -> [u8; 32] {
    var base: [u8; 32] = [0; 32]
    base[0] = 9
    x25519(scalar, &base)
}

// Whether a shared secret is all zeros (a low-order point, RFC 7748 §6.1),
// in time that does not depend on it.
pub fn x25519_is_zero(secret: &[u8; 32]) -> bool {
    var acc: u8 = 0
    for i in 0..32 {
        acc = acc | secret[i]
    }
    acc == 0
}
