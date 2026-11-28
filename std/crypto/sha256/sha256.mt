// std.crypto.sha256: SHA-256 (FIPS 180-4), the accelerated trait Sha256
// and its software implementation (docs/accel.md §3).
//
//     use std.crypto.sha256
//     let digest = await sha256.hash(&payload)
//
// hash() is what the compiler resolves: on a part whose manifest lists an
// engine for "sha256" its calls reach that engine's hash() in hal.accel,
// DMA-fed with the core asleep; elsewhere, and with `[accel] sha256 =
// "software"` in mote.toml, they reach the one below, which completes
// before its first poll returns. `mote size --accel` says which.

// The accelerated trait this module holds (docs/accel.md §2).
pub const ACCEL: Str = "sha256"

// What a driver generic over the implementation is written against: Soft
// here, the engine structs of hal.accel.
pub trait Sha256 {
    async fn digest(&mut self, data: &[u8]) -> [u8; 32]
}

// The round constants: the first 32 bits of the fractional parts of the
// cube roots of the first 64 primes (FIPS 180-4 §4.2.2).
const K: [u32; 64] in flash = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]

// The initial hash value (FIPS 180-4 §5.3.3).
const H0: [u32; 8] = [
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
]

// x rotated right by n, 1 ≤ n ≤ 31: the amounts masked, which proves the
// shifts and changes none of them.
fn rotr(x: u32, n: u8) -> u32 { (x >> (n & 31)) | (x << ((32 -% n) & 31)) }

// The compression function (FIPS 180-4 §6.2.2) over one block, with the
// message schedule kept as its last sixteen words. No check remains in it:
// every index is masked or a loop bound, every sum wraps.
#[checkfree]
pub fn compress(h: &mut [u32; 8], block: &[u8; 64]) {
    var w: [u32; 16] = [0; 16]
    for i in 0..16 {
        w[i] = (block[i * 4] as u32) << 24 | (block[i * 4 + 1] as u32) << 16 | (block[i * 4 + 2] as u32) << 8 | block[i * 4 + 3] as u32
    }
    var a = h[0]
    var b = h[1]
    var c = h[2]
    var d = h[3]
    var e = h[4]
    var f = h[5]
    var g = h[6]
    var hh = h[7]
    for i in 0..64 {
        // W_t: the block's word, or from the schedule's last sixteen
        var wt = w[i & 15]
        if i >= 16 {
            let w15 = w[(i + 1) & 15]
            let w2 = w[(i + 14) & 15]
            let s0 = rotr(w15, 7) ^ rotr(w15, 18) ^ (w15 >> 3)
            let s1 = rotr(w2, 17) ^ rotr(w2, 19) ^ (w2 >> 10)
            wt = wt +% s0 +% w[(i + 9) & 15] +% s1
            w[i & 15] = wt
        }
        let e1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)
        let ch = (e & f) ^ (~e & g)
        let t1 = hh +% e1 +% ch +% K[i] +% wt
        let e0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)
        // Maj(a, b, c) as (a & b) ^ (a & c) ^ (b & c) is, in four operations
        let maj = (a & (b ^ c)) ^ (b & c)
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

// The software implementation: the hash value so far, the bytes of a
// block not yet whole, and the bytes taken (a message of less than 4 GiB).
pub struct Soft {
    h: [u32; 8],
    buf: [u8; 64],
    fill: u8,
    len: u32,
}

pub fn new() -> Soft {
    Soft { h: H0, buf: [0; 64], fill: 0, len: 0 }
}

// Takes data into the hash. The fill count is a local while the bytes go
// in: a field written for every byte would be stored and loaded again
// each time.
pub fn update(s: &mut Soft, data: &[u8]) {
    var fill = s.fill
    for b in data {
        s.buf[fill & 63] = b
        fill = (fill & 63) + 1
        if fill == 64 {
            compress(&mut s.h, &s.buf)
            fill = 0
        }
    }
    s.fill = fill
    s.len = s.len +% data.len() as u32
}

// Pads the message (a 1 bit, zeros, its length in bits as 64 bits, FIPS
// 180-4 §5.1.1), and gives the digest; s is as new() made it afterwards.
pub fn finish(s: &mut Soft) -> [u8; 32] {
    let len = s.len
    let one: [u8; 1] = [0x80]
    let zero: [u8; 1] = [0]
    update(s, &one)
    while s.fill != 56 {
        update(s, &zero)
    }
    let tail: [u8; 8] = [0, 0, 0, (len >> 29) as u8, (len >> 21) as u8, (len >> 13) as u8, (len >> 5) as u8, (len << 3) as u8]
    update(s, &tail)
    var out: [u8; 32] = [0; 32]
    for i in 0..8 {
        out[i * 4] = (s.h[i] >> 24) as u8
        out[i * 4 + 1] = (s.h[i] >> 16) as u8
        out[i * 4 + 2] = (s.h[i] >> 8) as u8
        out[i * 4 + 3] = s.h[i] as u8
    }
    s.h = H0
    s.len = 0
    out
}

// The trait's method on Soft: completes before its first poll returns.
pub async fn digest(s: &mut Soft, data: &[u8]) -> [u8; 32] {
    update(s, data)
    finish(s)
}

// The SHA-256 of data at once, its state in this frame: on the stack
// while it runs, never in a task's state (docs/passes.md §9.1).
pub fn digest_of(data: &[u8]) -> [u8; 32] {
    var s = new()
    update(&mut s, data)
    finish(&mut s)
}

// The SHA-256 of data: the call the compiler resolves (docs/accel.md §2).
#[accel]
pub async fn hash(data: &[u8]) -> [u8; 32] { digest_of(data) }
