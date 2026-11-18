// hal.accel.rp2350_trng: the RP2350's true random number generator as the
// engine of std.crypto.rng (docs/accel.md §4.2). The TRNG (datasheet
// §12.12) samples a free-running ring oscillator into a 192-bit entropy
// holding register, EHR_DATA0..5; RNG_ISR's EHR_VALID says when a sample
// is whole, and reading EHR_DATA5 starts the next. The offsets and bits
// below are the pico-sdk's hardware/regs/trng.h.
//
// The engine owns the TRNG and the six words of a sample, handed out one
// a call: claim() claims TRNG once per program, so a second user of the
// TRNG is refused as a second claim of a pin is. It waits for a sample by
// polling RNG_ISR: no interrupt and no DMA, so its next() never sleeps.
//
// The boot ROM uses the TRNG before the program runs and leaves it out of
// reset with its source stopped, SAMPLE_CNT1 0 and every check bypassed
// (pico-bootrom-rp2350 src/main/arm/varm_boot_path.c; datasheet
// §12.12.4.1): a TRNG out of reset is not one ready for use. So the first
// claim of a boot cycles it through RESETS and configures it as datasheet
// §12.12.2 advises, its three checks on (DEBUG_CONTROL 0, their reset
// state), chain length 0 (TRNG_CONFIG) and 25 samples a bit (SAMPLE_CNT1:
// "for acceptable results with an average generation time of about 2
// milliseconds, use ROSC chain length settings of 0 or 1 and sample count
// settings of 20-25"), then starts the source. A run a check fails
// presents no sample (§12.12.3) and an autocorrelation failure stops the
// TRNG "until next reset" (trng.h, RNG_ISR_AUTOCORR_ERR): on any error bit
// the engine starts the TRNG again the same way.

use hal.device as dev

reg TRNG_RNG_ISR @0x400F0104 : u32 access ro
reg TRNG_RNG_ICR @0x400F0108 : u32 access wo
reg TRNG_CONFIG @0x400F010C : u32
reg TRNG_EHR_DATA0 @0x400F0114 : u32 access ro
reg TRNG_EHR_DATA1 @0x400F0118 : u32 access ro
reg TRNG_EHR_DATA2 @0x400F011C : u32 access ro
reg TRNG_EHR_DATA3 @0x400F0120 : u32 access ro
reg TRNG_EHR_DATA4 @0x400F0124 : u32 access ro
reg TRNG_EHR_DATA5 @0x400F0128 : u32 access ro
reg TRNG_RND_SOURCE_ENABLE @0x400F012C : u32
reg TRNG_SAMPLE_CNT1 @0x400F0130 : u32
reg TRNG_DEBUG_CONTROL @0x400F0138 : u32

// The ring oscillator's samples per bit.
const SAMPLE_CNT: u32 = 25

// RNG_ISR: EHR_VALID (0), AUTOCORR_ERR (1), CRNGT_ERR (2), VN_ERR (3).
const ISR_EHR_VALID: u32 = 1
const ISR_ERRORS: u32 = 0xE

// The words of the last sample not handed out yet: WORDS[LEFT - 1] next.
static var WORDS: [u32; 6] = [0; 6]
static var LEFT: u8 = 0
// Whether this boot has started the TRNG (a static: zero at every start).
static var STARTED: bool = false

// The engine: nothing but the claim.
pub affine struct Trng { z: () }

// The TRNG from reset: RESETS asserts and releases it, the checks and
// the chain length as reset leaves them, written all the same (the boot
// ROM's values do not survive the reset, but these are what the engine
// relies on), the sample count, every status bit cleared, the source on.
fn start() {
    RESETS_RESET.trng = 1
    RESETS_RESET.trng = 0
    while RESETS_RESET_DONE.trng == 0 {}
    TRNG_DEBUG_CONTROL = 0
    TRNG_CONFIG = 0
    TRNG_SAMPLE_CNT1 = SAMPLE_CNT
    TRNG_RNG_ICR = 0xF
    TRNG_RND_SOURCE_ENABLE = 1
    LEFT = 0
    STARTED = true
}

// Claims the engine (TRNG of the manifest), once per program; the first
// claim of a boot starts the TRNG.
#[claim(e)]
pub fn claim(e: dev.Engine) -> Trng {
    if !STARTED { start() }
    Trng { z: () }
}

// A whole sample: its six words into WORDS.
fn sample() {
    loop {
        let isr = TRNG_RNG_ISR as u32
        if isr & ISR_EHR_VALID != 0 { break }
        if isr & ISR_ERRORS != 0 { start() }
    }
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
