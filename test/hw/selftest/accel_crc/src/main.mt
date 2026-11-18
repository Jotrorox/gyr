// mote: check
// accel's bisection (docs/hw.md §15.2): its check 3 alone, the DMA's
// sniffer on both parts.
//
//   1. crc32.of("123456789") is the check value 0xCBF43926;
//   2. the reboot into BOOTSEL 2 s after the start.
use selftest
use std.math.crc32

const CHECK: [u8; 9] = "123456789"

async fn main() {
    let c = selftest.start()
    await selftest.check(await crc32.of(&CHECK) == 0xCBF43926, 1)
    await selftest.pass(&c, 2.s())
}
