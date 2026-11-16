// mote: check
// The accelerated-traits self-test (docs/hw.md §15, docs/accel.md §9):
// each trait as the part resolves it, on the board. On the RP2350 Sha256
// is the SHA-256 block fed by DMA, Rng the TRNG and Crc32 the DMA sniffer;
// on the RP2040 Crc32 is the sniffer and the others the software.
//
//   1. sha256.hash on FIPS 180-4's four examples (the empty message,
//      "abc", the 448-bit and the 896-bit messages) gives their digests;
//   2. sha256.hash and the software implementation, called by name, agree
//      on the first n bytes of a pattern for every n from 0 to 200;
//   3. crc32.of("123456789") is the check value 0xCBF43926;
//   4. 64 numbers from rng.next: every bit is 1 in one of them and 0 in
//      another (a source stuck at a value fails; a true one passes but
//      with a probability below 2^-58);
//   5. aes128 (software everywhere) on FIPS 197 Appendix C.1;
//   6. the reboot into BOOTSEL 3 s after the start.
use selftest
use std.crypto.{aes128, rng, sha256}
use std.math.crc32

const EMPTY: [u8; 0] = []
const ABC: [u8; 3] = "abc"
const M448: [u8; 56] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
const M896: [u8; 112] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"
const CHECK: [u8; 9] = "123456789"

const D_EMPTY: [u8; 32] = [0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c, 0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55]
const D_ABC: [u8; 32] = [0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad]
const D_448: [u8; 32] = [0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0, 0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39, 0xa3, 0x3c, 0xe4, 0x59, 0x64, 0xff, 0x21, 0x67, 0xf6, 0xec, 0xed, 0xd4, 0x19, 0xdb, 0x06, 0xc1]
const D_896: [u8; 32] = [0xcf, 0x5b, 0x16, 0xa7, 0x78, 0xaf, 0x83, 0x80, 0x03, 0x6c, 0xe5, 0x9e, 0x7b, 0x04, 0x92, 0x37, 0x0b, 0x24, 0x9b, 0x11, 0xe8, 0xf0, 0x7a, 0x51, 0xaf, 0xac, 0x45, 0x03, 0x7a, 0xfe, 0xe9, 0xd1]

// FIPS 197 Appendix C.1's AES-128 output (plaintext 00112233…ff, key
// 000102…0f).
const C1_OUT: [u8; 16] = [0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a]

static var PATTERN: [u8; 200] = [0; 200]

fn same(a: &[u8; 32], b: &[u8; 32]) -> bool {
    for i in 0..32 {
        if a[i] != b[i] { return false }
    }
    true
}

async fn main() {
    let c = selftest.start()
    let d0 = await sha256.hash(&EMPTY)
    await selftest.check(same(&d0, &D_EMPTY), 1)
    let d1 = await sha256.hash(&ABC)
    await selftest.check(same(&d1, &D_ABC), 1)
    let d2 = await sha256.hash(&M448)
    await selftest.check(same(&d2, &D_448), 1)
    let d3 = await sha256.hash(&M896)
    await selftest.check(same(&d3, &D_896), 1)
    for i in 0..200 {
        PATTERN[i] = (i *% 7 +% 3) as u8
    }
    var s = sha256.new()
    for n in 0..201 {
        let hw = await sha256.hash(&PATTERN[0..n])
        s.update(&PATTERN[0..n])
        let sw = s.finish()
        await selftest.check(same(&hw, &sw), 2)
    }
    await selftest.check(await crc32.of(&CHECK) == 0xCBF43926, 3)
    var ones: u32 = 0
    var zeros: u32 = 0
    for _ in 0..64 {
        let x = await rng.next()
        ones = ones | x
        zeros = zeros | ~x
    }
    await selftest.check(ones == 0xFFFFFFFF && zeros == 0xFFFFFFFF, 4)
    var key: [u8; 16] = [0; 16]
    var b: [u8; 16] = [0; 16]
    for i in 0..16 {
        key[i] = i as u8
        b[i] = (i * 17) as u8
    }
    await aes128.encrypt_ecb(&key, &mut b)
    var ok = true
    for i in 0..16 {
        if b[i] != C1_OUT[i] { ok = false }
    }
    await selftest.check(ok, 5)
    await selftest.pass(&c, 3.s())
}
