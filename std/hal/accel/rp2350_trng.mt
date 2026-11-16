// hal.accel.rp2350_trng: the RP2350's true random number generator as the
// engine of std.crypto.rng (docs/accel.md §4.2). The TRNG (datasheet
// §12.12) samples a free-running ring oscillator into a 192-bit entropy
// holding register, EHR_DATA0..5; TRNG_VALID says when a sample is whole,
// and reading EHR_DATA5 starts the next. The pico-sdk's headers in the
// tree have no hardware/regs/trng.h: the offsets below are the datasheet's
// register list as docs/accel.md §4.2 records it, marked there as not
// checked against a header.
//
// The engine owns the TRNG and the six words of a sample, handed out one
// a call: claim() claims TRNG once per program, so a second user of the
// TRNG is refused as a second claim of a pin is. It waits for a sample by
// polling TRNG_VALID (at SAMPLE_CNT1 = 32, 192 × 32 ring-oscillator
// samples): no interrupt and no DMA, so its next() never sleeps.

use hal.device as dev

reg TRNG_RNG_ISR @0x400F0104 : u32
reg TRNG_RNG_ICR @0x400F0108 : u32 access wo
reg TRNG_VALID @0x400F0110 : u32 access ro
reg TRNG_EHR_DATA0 @0x400F0114 : u32 access ro
reg TRNG_EHR_DATA1 @0x400F0118 : u32 access ro
reg TRNG_EHR_DATA2 @0x400F011C : u32 access ro
reg TRNG_EHR_DATA3 @0x400F0120 : u32 access ro
reg TRNG_EHR_DATA4 @0x400F0124 : u32 access ro
reg TRNG_EHR_DATA5 @0x400F0128 : u32 access ro
reg TRNG_RND_SOURCE_ENABLE @0x400F012C : u32
reg TRNG_SAMPLE_CNT1 @0x400F0130 : u32

// The ring oscillator's samples per bit.
const SAMPLE_CNT: u32 = 32

// The words of the last sample not handed out yet: WORDS[LEFT - 1] next.
static var WORDS: [u32; 6] = [0; 6]
static var LEFT: u8 = 0

// The engine: nothing but the claim.
pub affine struct Trng { z: () }

// Claims the engine (TRNG of the manifest), once per program, takes the
// block out of reset and starts the source.
#[claim(e)]
pub fn claim(e: dev.Engine) -> Trng {
    if RESETS_RESET.trng == 1 {
        RESETS_RESET.trng = 0
        while RESETS_RESET_DONE.trng == 0 {}
        TRNG_SAMPLE_CNT1 = SAMPLE_CNT
        TRNG_RND_SOURCE_ENABLE = 1
    }
    Trng { z: () }
}

// A whole sample: its six words into WORDS.
fn sample() {
    while TRNG_VALID as u32 & 1 == 0 {}
    WORDS[0] = TRNG_EHR_DATA0 as u32
    WORDS[1] = TRNG_EHR_DATA1 as u32
    WORDS[2] = TRNG_EHR_DATA2 as u32
    WORDS[3] = TRNG_EHR_DATA3 as u32
    WORDS[4] = TRNG_EHR_DATA4 as u32
    WORDS[5] = TRNG_EHR_DATA5 as u32   // the last: the next sample starts
    TRNG_RNG_ICR = 1                   // EHR_VALID's interrupt bit
    LEFT = 6
}

// std.crypto.rng's Rng on the engine.
pub async fn next_u32(e: &mut Trng) -> u32 {
    if LEFT == 0 { sample() }
    LEFT -= 1
    WORDS[LEFT as usize % 6]
}

// What std.crypto.rng's next() resolves to on the RP2350.
#[accel]
pub async fn next() -> u32 {
    var e = claim(TRNG)
    let x = await next_u32(&mut e)
    e.leak()
    x
}
