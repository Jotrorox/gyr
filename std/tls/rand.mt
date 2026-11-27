// std.tls's random bytes on a part (docs/tls.md §8): std.crypto.rng's
// next(), which is the part's true RNG where its manifest lists one (the
// RP2350's TRNG, the ESP32-C3's RNG, docs/accel.md) and otherwise the
// software generator, as unpredictable as what the program seeded it
// with: a program on such a part must seed it (rng.seed) or state
// `requires = ["accel.rng"]`.
use std.crypto.rng

async fn random(out: &mut [u8]) {
    var i: usize = 0
    while i < out.len() {
        let v = await rng.next()
        var k: usize = 0
        while k < 4 && i < out.len() {
            out[i] = (v >> (k * 8) as u32) as u8
            i += 1
            k += 1
        }
    }
}
