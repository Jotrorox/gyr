// mote: check
// requires = ["accel.sha256"] against [accel] sha256 = "software"
// (docs/accel.md §7): the package will not take the software fallback
// the project chose, so its use is refused.
// error@+1: package 'strict' cannot be used on the rp2350: it requires accel.sha256, and mote.toml's [accel] sha256 = "software" keeps the rp2350's engine out (it has: ram = 520 KB, flash = 4 MB, softfloat, softfloat64, fpu32, datastacks, dma, usb, cores = 2, programs = pio, accel.sha256 = software, accel.rng, accel.crc32)
use strict

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    OUT = await strict.tag(&ABC)
}
