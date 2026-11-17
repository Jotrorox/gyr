// hal.accel.esp32c3_rng: the ESP32-C3's random number generator as the
// engine of std.crypto.rng (docs/accel.md §4.6). The generator (TRM v1.1,
// chapter "Random Number Generator") mixes thermal noise from the RF
// subsystem or the SAR ADC into a word the program reads from RNG_DATA
// (APB_CTRL_RND_DATA in regs.mt, at 0x600260B0). It needs no clock or
// claim of its own, and no wait for a sample: a read is always valid, and
// a new word is ready every few APB cycles. next() xors 16 reads, as
// ESP-IDF's esp_random xors every read of the 16 APB cycles it waits
// between two words, so that a number holds at least a whole new word.
//
// What is random depends on the noise sources: with the radio and the SAR
// ADC's entropy source both off the words are pseudo-random (the TRM). No
// Mote program turns either on yet; docs/accel.md §4.6 says what is open.
//
// The engine owns the register: claim() claims RNG_ENGINE once per
// program, so a second user of it is refused as a second claim of a pin is.

use hal.device as dev

// The reads a number xors.
const READS: u32 = 16

// The engine: nothing but the claim.
pub affine struct Rng { z: () }

#[claim(e)]
pub fn claim(e: dev.Engine) -> Rng { Rng { z: () } }

// A number from RNG_DATA.
pub fn word(e: &mut Rng) -> u32 {
    var x: u32 = 0
    var i: u32 = 0
    while i < READS {
        x ^= APB_CTRL_RND_DATA as u32
        i += 1
    }
    x
}

// std.crypto.rng's Rng on the engine.
pub async fn next_u32(e: &mut Rng) -> u32 { word(e) }

// What std.crypto.rng's next() resolves to on the ESP32-C3.
#[accel]
pub async fn next() -> u32 {
    var e = claim(RNG_ENGINE)
    let x = word(&mut e)
    e.leak()
    x
}
