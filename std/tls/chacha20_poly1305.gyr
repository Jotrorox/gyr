// RFC 8439 ChaCha20 stream cipher, Poly1305 one-time authenticator,
// and AEAD_CHACHA20_POLY1305 for TLS 1.3 (TLS_CHACHA20_POLY1305_SHA256).

fn cc_rotl(v: u32, n: u8) -> u32 {
    (v << (n & 31)) | (v >> ((32 -% n) & 31))
}

fn cc_le32(b: &[u8], off: usize) -> u32 {
    (b[off] as u32) |
        ((b[off + 1] as u32) << 8) |
        ((b[off + 2] as u32) << 16) |
        ((b[off + 3] as u32) << 24)
}

fn cc_put_le32(out: &mut [u8], off: usize, v: u32) {
    out[off] = v as u8
    out[off + 1] = (v >> 8) as u8
    out[off + 2] = (v >> 16) as u8
    out[off + 3] = (v >> 24) as u8
}

// RFC 8439 §2.3's block function on the state st (§2.3: the constants,
// the key, the counter, the nonce): the twenty rounds, the quarter round of
// §2.1 on four of sixteen words held as locals, then the words added to
// the state, little endian (the key stream's serialisation, §2.3.2).
fn cc_block(st: &[u32; 16], out: &mut [u32le; 16]) {
    var x0 = st[0]
    var x1 = st[1]
    var x2 = st[2]
    var x3 = st[3]
    var x4 = st[4]
    var x5 = st[5]
    var x6 = st[6]
    var x7 = st[7]
    var x8 = st[8]
    var x9 = st[9]
    var x10 = st[10]
    var x11 = st[11]
    var x12 = st[12]
    var x13 = st[13]
    var x14 = st[14]
    var x15 = st[15]
    for _ in 0..10 {
        x0 = x0 +% x4
        x12 = cc_rotl(x12 ^ x0, 16)
        x8 = x8 +% x12
        x4 = cc_rotl(x4 ^ x8, 12)
        x0 = x0 +% x4
        x12 = cc_rotl(x12 ^ x0, 8)
        x8 = x8 +% x12
        x4 = cc_rotl(x4 ^ x8, 7)
        x1 = x1 +% x5
        x13 = cc_rotl(x13 ^ x1, 16)
        x9 = x9 +% x13
        x5 = cc_rotl(x5 ^ x9, 12)
        x1 = x1 +% x5
        x13 = cc_rotl(x13 ^ x1, 8)
        x9 = x9 +% x13
        x5 = cc_rotl(x5 ^ x9, 7)
        x2 = x2 +% x6
        x14 = cc_rotl(x14 ^ x2, 16)
        x10 = x10 +% x14
        x6 = cc_rotl(x6 ^ x10, 12)
        x2 = x2 +% x6
        x14 = cc_rotl(x14 ^ x2, 8)
        x10 = x10 +% x14
        x6 = cc_rotl(x6 ^ x10, 7)
        x3 = x3 +% x7
        x15 = cc_rotl(x15 ^ x3, 16)
        x11 = x11 +% x15
        x7 = cc_rotl(x7 ^ x11, 12)
        x3 = x3 +% x7
        x15 = cc_rotl(x15 ^ x3, 8)
        x11 = x11 +% x15
        x7 = cc_rotl(x7 ^ x11, 7)
        x0 = x0 +% x5
        x15 = cc_rotl(x15 ^ x0, 16)
        x10 = x10 +% x15
        x5 = cc_rotl(x5 ^ x10, 12)
        x0 = x0 +% x5
        x15 = cc_rotl(x15 ^ x0, 8)
        x10 = x10 +% x15
        x5 = cc_rotl(x5 ^ x10, 7)
        x1 = x1 +% x6
        x12 = cc_rotl(x12 ^ x1, 16)
        x11 = x11 +% x12
        x6 = cc_rotl(x6 ^ x11, 12)
        x1 = x1 +% x6
        x12 = cc_rotl(x12 ^ x1, 8)
        x11 = x11 +% x12
        x6 = cc_rotl(x6 ^ x11, 7)
        x2 = x2 +% x7
        x13 = cc_rotl(x13 ^ x2, 16)
        x8 = x8 +% x13
        x7 = cc_rotl(x7 ^ x8, 12)
        x2 = x2 +% x7
        x13 = cc_rotl(x13 ^ x2, 8)
        x8 = x8 +% x13
        x7 = cc_rotl(x7 ^ x8, 7)
        x3 = x3 +% x4
        x14 = cc_rotl(x14 ^ x3, 16)
        x9 = x9 +% x14
        x4 = cc_rotl(x4 ^ x9, 12)
        x3 = x3 +% x4
        x14 = cc_rotl(x14 ^ x3, 8)
        x9 = x9 +% x14
        x4 = cc_rotl(x4 ^ x9, 7)
    }
    out[0] = (x0 +% st[0]) as u32le
    out[1] = (x1 +% st[1]) as u32le
    out[2] = (x2 +% st[2]) as u32le
    out[3] = (x3 +% st[3]) as u32le
    out[4] = (x4 +% st[4]) as u32le
    out[5] = (x5 +% st[5]) as u32le
    out[6] = (x6 +% st[6]) as u32le
    out[7] = (x7 +% st[7]) as u32le
    out[8] = (x8 +% st[8]) as u32le
    out[9] = (x9 +% st[9]) as u32le
    out[10] = (x10 +% st[10]) as u32le
    out[11] = (x11 +% st[11]) as u32le
    out[12] = (x12 +% st[12]) as u32le
    out[13] = (x13 +% st[13]) as u32le
    out[14] = (x14 +% st[14]) as u32le
    out[15] = (x15 +% st[15]) as u32le
}

// The initial state of §2.3 for key, counter and nonce.
fn cc_state(key: &[u8; 32], counter: u32, nonce: &[u8; 12]) -> [u32; 16] {
    [
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        cc_le32(key, 0), cc_le32(key, 4), cc_le32(key, 8), cc_le32(key, 12),
        cc_le32(key, 16), cc_le32(key, 20), cc_le32(key, 24), cc_le32(key, 28),
        counter, cc_le32(nonce, 0), cc_le32(nonce, 4), cc_le32(nonce, 8),
    ]
}

// RFC 8439 §2.3 ChaCha20 block function (20 rounds).
pub fn chacha20_block(key: &[u8; 32], counter: u32, nonce: &[u8; 12]) -> [u8; 64] {
    let st = cc_state(key, counter, nonce)
    var ks: [u32le; 16] = [0; 16]
    cc_block(&st, &mut ks)
    ks.to_bytes()
}

// RFC 8439 §2.4 ChaCha20 encryption / decryption in place: a block of the
// key stream per 64 bytes of data, xored into it, sixteen bytes at a time
// while a whole block remains, then byte by byte.
pub fn chacha20_xor(key: &[u8; 32], counter: u32, nonce: &[u8; 12], data: &mut [u8]) {
    var st = cc_state(key, counter, nonce)
    var ks: [u32le; 16] = [0; 16]
    var off: usize = 0
    let n = data.len()
    while off < n {
        cc_block(&st, &mut ks)
        st[12] = st[12] +% 1
        let block = ks.to_bytes()
        if n - off >= 64 {
            for q in 0..4 {
                let v = simd<u8, 16>.load(data, off + q * 16) ^ simd<u8, 16>.load(&block, q * 16)
                v.store(data, off + q * 16)
            }
        } else {
            var j: usize = 0
            while off + j < n {
                data[off + j] = data[off + j] ^ block[j]
                j += 1
            }
        }
        off += 64
    }
}

// ---- Poly1305 (RFC 8439 §2.5, 5 x 26-bit limbs) -----------------------------

pub struct Poly1305 {
    r: [u32; 5],
    h: [u32; 5],
    pad: [u32; 4],
    buf: [u8; 16],
    leftover: usize,
}

pub fn poly1305_init(otk: &[u8; 32]) -> Poly1305 {
    let r0 = cc_le32(otk, 0) & 0x03FF_FFFF
    let r1 = (cc_le32(otk, 3) >> 2) & 0x03FF_FF03
    let r2 = (cc_le32(otk, 6) >> 4) & 0x03FF_C0FF
    let r3 = (cc_le32(otk, 9) >> 6) & 0x03F0_3FFF
    let r4 = (cc_le32(otk, 12) >> 8) & 0x000F_FFFF
    Poly1305 {
        r: [r0, r1, r2, r3, r4],
        h: [0; 5],
        pad: [cc_le32(otk, 16), cc_le32(otk, 20), cc_le32(otk, 24), cc_le32(otk, 28)],
        buf: [0; 16],
        leftover: 0,
    }
}

fn p1305_block(st: &mut Poly1305, m: &[u8], off: usize, is_final_partial: bool) {
    let hibit: u32 = if is_final_partial { 0 } else { 1 << 24 }
    let r0 = st.r[0] as u64
    let r1 = st.r[1] as u64
    let r2 = st.r[2] as u64
    let r3 = st.r[3] as u64
    let r4 = st.r[4] as u64
    let s1 = r1 * 5
    let s2 = r2 * 5
    let s3 = r3 * 5
    let s4 = r4 * 5

    var h0 = (st.h[0] +% (cc_le32(m, off) & 0x03FF_FFFF)) as u64
    var h1 = (st.h[1] +% ((cc_le32(m, off + 3) >> 2) & 0x03FF_FFFF)) as u64
    var h2 = (st.h[2] +% ((cc_le32(m, off + 6) >> 4) & 0x03FF_FFFF)) as u64
    var h3 = (st.h[3] +% ((cc_le32(m, off + 9) >> 6) & 0x03FF_FFFF)) as u64
    var h4 = (st.h[4] +% ((cc_le32(m, off + 12) >> 8) | hibit)) as u64

    let d0 = h0 * r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1
    var d1 = h0 * r1 + h1 * r0 + h2 * s4 + h3 * s3 + h4 * s2
    var d2 = h0 * r2 + h1 * r1 + h2 * r0 + h3 * s4 + h4 * s3
    var d3 = h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * s4
    var d4 = h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0

    var c = d0 >> 26
    h0 = d0 & 0x03FF_FFFF
    d1 += c
    c = d1 >> 26
    h1 = d1 & 0x03FF_FFFF
    d2 += c
    c = d2 >> 26
    h2 = d2 & 0x03FF_FFFF
    d3 += c
    c = d3 >> 26
    h3 = d3 & 0x03FF_FFFF
    d4 += c
    c = d4 >> 26
    h4 = d4 & 0x03FF_FFFF
    h0 += c * 5
    c = h0 >> 26
    h0 = h0 & 0x03FF_FFFF
    h1 += c

    st.h[0] = h0 as u32
    st.h[1] = h1 as u32
    st.h[2] = h2 as u32
    st.h[3] = h3 as u32
    st.h[4] = h4 as u32
}

pub fn poly1305_update(st: &mut Poly1305, data: &[u8]) {
    var off: usize = 0
    if st.leftover > 0 {
        while st.leftover < 16 && off < data.len() {
            st.buf[st.leftover] = data[off]
            st.leftover += 1
            off += 1
        }
        if st.leftover == 16 {
            let b = st.buf
            p1305_block(st, &b, 0, false)
            st.leftover = 0
        }
    }
    while off + 16 <= data.len() {
        p1305_block(st, data, off, false)
        off += 16
    }
    while off < data.len() {
        st.buf[st.leftover] = data[off]
        st.leftover += 1
        off += 1
    }
}

fn p1305_pad16(st: &mut Poly1305, len: usize) {
    let rem = len & 15
    if rem != 0 {
        let zeros: [u8; 16] = [0; 16]
        poly1305_update(st, &zeros[0..16 - rem])
    }
}

pub fn poly1305_finish(st: &mut Poly1305) -> [u8; 16] {
    if st.leftover > 0 {
        var b = st.buf
        b[st.leftover] = 1
        var i = st.leftover + 1
        while i < 16 {
            b[i] = 0
            i += 1
        }
        p1305_block(st, &b, 0, true)
        st.leftover = 0
    }

    var h0 = st.h[0]
    var h1 = st.h[1]
    var h2 = st.h[2]
    var h3 = st.h[3]
    var h4 = st.h[4]

    var c = h1 >> 26
    h1 = h1 & 0x03FF_FFFF
    h2 = h2 +% c
    c = h2 >> 26
    h2 = h2 & 0x03FF_FFFF
    h3 = h3 +% c
    c = h3 >> 26
    h3 = h3 & 0x03FF_FFFF
    h4 = h4 +% c
    c = h4 >> 26
    h4 = h4 & 0x03FF_FFFF
    h0 = h0 +% (c *% 5)
    c = h0 >> 26
    h0 = h0 & 0x03FF_FFFF
    h1 = h1 +% c

    // Compute g = h + 5 - 2^130; select g if h >= 2^130 - 5 (constant time).
    var g0 = h0 +% 5
    c = g0 >> 26
    g0 = g0 & 0x03FF_FFFF
    var g1 = h1 +% c
    c = g1 >> 26
    g1 = g1 & 0x03FF_FFFF
    var g2 = h2 +% c
    c = g2 >> 26
    g2 = g2 & 0x03FF_FFFF
    var g3 = h3 +% c
    c = g3 >> 26
    g3 = g3 & 0x03FF_FFFF
    let g4 = h4 +% c -% (1 << 26)

    // mask = 0xFFFFFFFF if g4 did not borrow (bit 31 == 0), else 0.
    let mask = ((g4 >> 31) -% 1)
    let nmask = ~mask
    h0 = (h0 & nmask) | (g0 & mask)
    h1 = (h1 & nmask) | (g1 & mask)
    h2 = (h2 & nmask) | (g2 & mask)
    h3 = (h3 & nmask) | (g3 & mask)
    h4 = (h4 & nmask) | (g4 & mask)

    // Pack 5 x 26-bit limbs into 4 x 32-bit words and add pad (mod 2^128).
    let w0 = h0 | (h1 << 26)
    let w1 = (h1 >> 6) | (h2 << 20)
    let w2 = (h2 >> 12) | (h3 << 14)
    let w3 = (h3 >> 18) | (h4 << 8)

    var f = (w0 as u64) + (st.pad[0] as u64)
    let t0 = f as u32
    f = (w1 as u64) + (st.pad[1] as u64) + (f >> 32)
    let t1 = f as u32
    f = (w2 as u64) + (st.pad[2] as u64) + (f >> 32)
    let t2 = f as u32
    f = (w3 as u64) + (st.pad[3] as u64) + (f >> 32)
    let t3 = f as u32

    var tag: [u8; 16] = [0; 16]
    cc_put_le32(&mut tag, 0, t0)
    cc_put_le32(&mut tag, 4, t1)
    cc_put_le32(&mut tag, 8, t2)
    cc_put_le32(&mut tag, 12, t3)
    tag
}

pub fn poly1305_mac(otk: &[u8; 32], msg: &[u8]) -> [u8; 16] {
    var st = poly1305_init(otk)
    poly1305_update(&mut st, msg)
    poly1305_finish(&mut st)
}

// ---- AEAD_CHACHA20_POLY1305 (RFC 8439 §2.8) ---------------------------------

fn aead_compute_tag(
    key: &[u8; 32],
    nonce: &[u8; 12],
    aad: &[u8],
    ciphertext: &[u8],
) -> [u8; 16] {
    let block0 = chacha20_block(key, 0, nonce)
    var otk: [u8; 32] = [0; 32]
    for i in 0..32 { otk[i] = block0[i] }
    var st = poly1305_init(&otk)
    poly1305_update(&mut st, aad)
    p1305_pad16(&mut st, aad.len())
    poly1305_update(&mut st, ciphertext)
    p1305_pad16(&mut st, ciphertext.len())
    var lens: [u8; 16] = [0; 16]
    let al = aad.len() as u64
    let cl = ciphertext.len() as u64
    cc_put_le32(&mut lens, 0, al as u32)
    cc_put_le32(&mut lens, 4, (al >> 32) as u32)
    cc_put_le32(&mut lens, 8, cl as u32)
    cc_put_le32(&mut lens, 12, (cl >> 32) as u32)
    poly1305_update(&mut st, &lens)
    poly1305_finish(&mut st)
}

// Encrypts `buf` in place and returns the 16-byte Poly1305 authentication tag.
pub fn aead_seal_in_place(
    key: &[u8; 32],
    nonce: &[u8; 12],
    aad: &[u8],
    buf: &mut [u8],
) -> [u8; 16] {
    chacha20_xor(key, 1, nonce, buf)
    aead_compute_tag(key, nonce, aad, buf)
}

// Authenticates `buf` against `tag` in constant time; decrypts `buf` in place
// and returns true only when authentication succeeds.
pub fn aead_open_in_place(
    key: &[u8; 32],
    nonce: &[u8; 12],
    aad: &[u8],
    buf: &mut [u8],
    tag: &[u8; 16],
) -> bool {
    let expected = aead_compute_tag(key, nonce, aad, buf)
    if !ct_eq(&expected, tag) {
        return false
    }
    chacha20_xor(key, 1, nonce, buf)
    true
}
