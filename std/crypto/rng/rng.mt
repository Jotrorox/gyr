// std.crypto.rng: random numbers, the accelerated trait Rng and its
// software implementation (docs/accel.md §3.4).
//
//     use std.crypto.rng
//     rng.seed(entropy)           // whatever the program has: see below
//     let x = await rng.next()
//
// next() is what the compiler resolves: on a part whose manifest lists an
// engine for "rng" (the RP2350's TRNG) its calls reach that engine's
// next() in hal.accel, a true random number; elsewhere, and with `[accel]
// rng = "software"` in mote.toml, the generator below, which completes
// before its first poll returns.
//
// The software generator is xoshiro128** (Blackman and Vigna, 2018): four
// words of state, a fast generator with good statistics and NOT a
// cryptographic one; its output says everything about its state. It is
// only as unpredictable as its seed. The concept seeds it from ADC noise;
// no part in the tree has an ADC HAL yet, so the hook is seed(): until a
// program calls it the generator starts from the same state at every
// reset (seed 0) and gives the same sequence, which tests lock. A program
// that needs unpredictable numbers on a part without a TRNG passes seed()
// what entropy it has (an ADC's low bits, a timer's value at a human's
// button press), or states `requires = ["accel.rng"]` in its mote.toml
// so that a part without a true RNG is refused (docs/accel.md §7).

// The accelerated trait this module holds (docs/accel.md §2).
pub const ACCEL: Str = "rng"

// What a driver generic over the implementation is written against.
pub trait Rng {
    async fn next_u32(&mut self) -> u32
}

// The software implementation: xoshiro128**'s state, never all zero.
pub struct Soft {
    pub s: [u32; 4],
}

// MurmurHash3's finaliser: a bijection of u32 that mixes every bit.
fn fmix(x: u32) -> u32 {
    var h = x
    h = h ^ (h >> 16)
    h = h *% 0x85EBCA6B
    h = h ^ (h >> 13)
    h = h *% 0xC2B2AE35
    h ^ (h >> 16)
}

// A generator from seed: the state's words are fmix of seed, seed +
// 0x9E3779B9, … (four distinct inputs, so never all zero).
pub fn from_seed(seed: u32) -> Soft {
    var g = Soft { s: [0; 4] }
    for k in 0..4 {
        g.s[k] = fmix(seed +% (k as u32) *% 0x9E3779B9)
    }
    g
}

// x rotated left by k, 1 ≤ k ≤ 31 (masked: no shift check remains).
fn rotl(x: u32, k: u8) -> u32 { (x << (k & 31)) | (x >> ((32 -% k) & 31)) }

// The next number of g (xoshiro128**'s next()).
pub fn step(g: &mut Soft) -> u32 {
    let r = rotl(g.s[1] *% 5, 7) *% 9
    let t = g.s[1] << 9
    g.s[2] = g.s[2] ^ g.s[0]
    g.s[3] = g.s[3] ^ g.s[1]
    g.s[1] = g.s[1] ^ g.s[2]
    g.s[0] = g.s[0] ^ g.s[3]
    g.s[2] = g.s[2] ^ t
    g.s[3] = rotl(g.s[3], 11)
    r
}

// The trait's method on Soft: completes before its first poll returns.
pub async fn next_u32(g: &mut Soft) -> u32 { step(g) }

// The program's generator, as from_seed(0) makes it (the test
// seed_zero_state checks the words), until seed() is called.
static var GEN: Soft = Soft { s: [0, 0x92CA2F0E, 0x3CD6E3F3, 0x1B147DCC] }

// Mixes entropy into the program's generator: its state is
// from_seed(entropy ^ its next number), so that every call adds to what
// the generator had. The hook a part's noise source calls; on a part
// whose Rng resolved to hardware it changes nothing the program sees.
pub fn seed(entropy: u32) {
    GEN = from_seed(entropy ^ step(&mut GEN))
}

// The next random number: the call the compiler resolves (docs/accel.md
// §2).
#[accel]
pub async fn next() -> u32 { step(&mut GEN) }
