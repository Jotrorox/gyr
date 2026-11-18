// mote: check
// accel's bisection (docs/hw.md §15.2): its check 4 alone, the TRNG (on
// the RP2040 the software), which the boot ROM leaves stopped
// (docs/accel.md §4.2).
//
//   1. 64 numbers from rng.next: every bit is 1 in one of them and 0 in
//      another (a source stuck at a value fails; a true one passes but
//      with a probability below 2^-58);
//   2. the reboot into BOOTSEL 2 s after the start.
use selftest
use std.crypto.rng

async fn main() {
    let c = selftest.start()
    var ones: u32 = 0
    var zeros: u32 = 0
    for _ in 0..64 {
        let x = await rng.next()
        ones = ones | x
        zeros = zeros | ~x
    }
    await selftest.check(ones == 0xFFFFFFFF && zeros == 0xFFFFFFFF, 1)
    await selftest.pass(&c, 2.s())
}
