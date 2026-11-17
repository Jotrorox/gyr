// mote: check
// Sha256 on the ESP32-C3 in the simulator (docs/accel.md §4.4, §9): as
// ../sha256.mt on the RP2350, FIPS 180-4's four examples through
// sha256.hash against the standard's digests, then hash() against the
// software, called directly, on the first n bytes of a pattern for every n
// from 0 to 300; out on UART0's GPIO21: "PPPP" and the count of lengths
// whose digests differ, 0. hash() is the SHA accelerator's
// (sha256.run.sim); with [accel] sha256 = "software" the software's
// (soft/). main is a plain fn: the C3 has no executor yet (task 56b), and
// the engine never suspends, so each .block() is the call.
use hal.uart
use std.crypto.sha256

const EMPTY: [u8; 0] = []
const ABC: [u8; 3] = "abc"
const M448: [u8; 56] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
const M896: [u8; 112] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"

// FIPS 180-4's (and its examples document's) digests of the four.
const D_EMPTY: [u8; 32] = [0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55]
const D_ABC: [u8; 32] = [0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad]
const D_448: [u8; 32] = [0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0, 0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39, 0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff, 0x21, 0x67, 0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1]
const D_896: [u8; 32] = [0xcf, 0x5b, 0x16, 0xa7, 0x78, 0xaf, 0x83, 0x80, 0x03, 0x6c, 0xe5, 0x9e, 0x7b, 0x04, 0x92, 0x37, 0x0b, 0x24, 0x9b, 0x11, 0xe8, 0xf0, 0x7a, 0x51, 0xaf, 0xac, 0x45, 0x03, 0x7a, 0xfe, 0xe9, 0xd1]

static var PATTERN: [u8; 300] = [0; 300]

fn same(a: &[u8; 32], b: &[u8; 32]) -> bool {
    for i in 0..32 {
        if a[i] != b[i] { return false }
    }
    true
}

fn vector(data: &[u8], want: &[u8; 32]) -> u8 {
    let d = sha256.hash(data).block()
    if same(&d, want) { b'P' } else { b'F' }
}

fn main() -> never {
    var tx = uart.tx(GPIO21, baud = 115200)
    tx.write(vector(&EMPTY, &D_EMPTY)).block()
    tx.write(vector(&ABC, &D_ABC)).block()
    tx.write(vector(&M448, &D_448)).block()
    tx.write(vector(&M896, &D_896)).block()
    for i in 0..300 {
        PATTERN[i] = (i *% 7 +% 3) as u8
    }
    var differ: u8 = 0
    var s = sha256.new()
    for n in 0..301 {
        let hw = sha256.hash(&PATTERN[0..n]).block()
        s.update(&PATTERN[0..n])
        let sw = s.finish()
        if !same(&hw, &sw) { differ += 1 }
    }
    tx.write(differ).block()
    loop {}
}
