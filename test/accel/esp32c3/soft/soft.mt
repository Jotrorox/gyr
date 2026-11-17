// mote: size --accel
// [accel] sha256, aes128 and rng = "software" in this project's mote.toml
// (docs/accel.md §2.3): on the ESP32-C3, which has the three engines, the
// calls are the software's. FIPS 180-4's "abc" and FIPS 197's Appendix B,
// as ../sha256.mt and ../aes128.mt check them on the engines, then three
// numbers of the software generator from seed 0; soft.run.sim runs it,
// and neither accelerator nor RNG_DATA is touched.
use hal.uart
use std.crypto.{aes128, rng, sha256}

const ABC: [u8; 3] = "abc"
const D_ABC: [u8; 32] = [0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad]
const B_IN: [u8; 16] = [0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d, 0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34]
const B_KEY: [u8; 16] = [0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c]
const B_OUT: [u8; 16] = [0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb, 0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32]

fn same(a: &[u8], b: &[u8]) -> bool {
    for i in 0..a.len() {
        if a[i] != b[i] { return false }
    }
    true
}

fn main() -> never {
    var tx = uart.tx(GPIO21, baud = 115200)
    let d = sha256.hash(&ABC).block()
    tx.write(if same(&d, &D_ABC) { b'P' } else { b'F' }).block()
    var b = B_IN
    aes128.encrypt_ecb(&B_KEY, &mut b).block()
    tx.write(if same(&b, &B_OUT) { b'P' } else { b'F' }).block()
    for _ in 0..3 {
        tx.write((rng.next().block() >> 24) as u8).block()
    }
    loop {}
}
