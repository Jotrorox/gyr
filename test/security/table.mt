// mote: size --mpu
// The region table of a full layout (docs/security.md §4, §7): two cores,
// a data stack and code in SRAM. The rows in their order: a guard under
// core 0's stack (above core 1's top), one under core 1's (above the
// statics and the code in SRAM), one above data stack 0; .ramtext, the one
// executable RAM, on the granule; flash, the boot ROM, the RAM, the
// peripherals. The MPU's regions are the rows without the guards, each
// guard a hole in the RAM: the boot ROM and flash one region, the RAM in
// four around the guards and .ramtext: seven of the M33's eight.
// err_regions.mt has two data stacks more and needs nine.
use hal.cpu

static var total: u32 = 0
static var other: u32 = 0

#[ram]
fn mix(x: u32) -> u32 { x *% 1664525 +% 1013904223 }

core 1 {
    loop {
        other = mix(other)
    }
}

fn main() -> never {
    var xs: [u32; >..] = []
    for i in 0..8 { xs.push(mix(i)) }
    total = xs[2]
    loop { cpu.wfe() }
}
