// mote: check
// Two users of one engine collide like two claims of a pin (docs/accel.md
// §4) on the ESP32-C3 too: aes128.encrypt_ecb resolves to the AES
// accelerator, whose module claims AES_ENGINE, and the program claims the
// engine for itself. With [accel] aes128 = "software" (soft/) the same
// program would be accepted.
use hal.accel.esp32c3_aes as engine
use std.crypto.aes128

const KEY: [u8; 16] = [0; 16]

static var OUT: [u8; 16] = [0; 16]

fn main() -> never {
    // error@+1: the engine AES_ENGINE is claimed by hal.accel.esp32c3_aes, the engine an accelerated trait the program uses resolved to (mote size --accel; docs/accel.md §4)
    var e = engine.claim(AES_ENGINE)
    var b: [u8; 16] = [0; 16]
    aes128.encrypt_ecb(&KEY, &mut b).block()
    OUT = b
    e.leak()
    loop {}
}
