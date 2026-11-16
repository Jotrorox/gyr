// mote: size --accel
// [accel] sha256 = "software" in this project's mote.toml (docs/accel.md
// §2.3): on the RP2350, which has the SHA-256 block, sha256.hash is the
// software's. FIPS 180-4's "abc" and 896-bit message, as ../sha256.mt
// checks them on the engine; soft.run.sim runs it, and neither the SHA-256
// block nor a DMA channel is touched.
use hal.uart
use std.crypto.sha256

const ABC: [u8; 3] = "abc"
const M896: [u8; 112] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"
const D_ABC: [u8; 32] = [0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad]
const D_896: [u8; 32] = [0xcf, 0x5b, 0x16, 0xa7, 0x78, 0xaf, 0x83, 0x80, 0x03, 0x6c, 0xe5, 0x9e, 0x7b, 0x04, 0x92, 0x37, 0x0b, 0x24, 0x9b, 0x11, 0xe8, 0xf0, 0x7a, 0x51, 0xaf, 0xac, 0x45, 0x03, 0x7a, 0xfe, 0xe9, 0xd1]

fn same(a: &[u8; 32], b: &[u8; 32]) -> bool {
    for i in 0..32 {
        if a[i] != b[i] { return false }
    }
    true
}

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let a = await sha256.hash(&ABC)
    await tx.write(if same(&a, &D_ABC) { b'P' } else { b'F' })
    let b = await sha256.hash(&M896)
    await tx.write(if same(&b, &D_896) { b'P' } else { b'F' })
    tx.leak()
}
