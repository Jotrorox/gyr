// mote: check --std ../../std --target rp2040
// requires = ["accel.sha256"] (docs/accel.md §7): the RP2040's manifest
// lists no SHA-256 engine, so the strict package is refused at its use;
// on the RP2350 it is accepted (requires_rp2350.mt).
// error@+1: package 'strict' cannot be used on the rp2040: it requires accel.sha256, and the rp2040 does not have accel.sha256 (it has: ram = 264 KB, flash = 2 MB, softfloat, softfloat64, datastacks, dma, usb, cores = 2, programs = pio, accel.crc32)
use strict

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    OUT = await strict.tag(&ABC)
}
