// mote: size --accel --target esp32c3
// mote size --accel (docs/accel.md §6) on the ESP32-C3: a program that
// uses the four accelerated traits. Its manifest lists engines for sha256,
// aes128 and rng; crc32 has none on the part and stays the table. The C3
// has no executor of its own yet (its interrupts are task 56b's), so main
// is a plain fn and each call is a .block(): the engines never suspend,
// and every .block() becomes the call (docs/async.md §10).
use std.crypto.{aes128, rng, sha256}
use std.math.crc32

const MSG: [u8; 9] = "123456789"
const KEY: [u8; 16] = [0; 16]

static var OUT: [u32; 4] = [0; 4]

fn main() -> never {
    let d = sha256.hash(&MSG).block()
    var b: [u8; 16] = [0; 16]
    aes128.encrypt_ecb(&KEY, &mut b).block()
    OUT[0] = d[0] as u32 | (b[0] as u32) << 8
    OUT[1] = rng.next().block()
    OUT[2] = crc32.of(&MSG).block()
    loop {}
}
