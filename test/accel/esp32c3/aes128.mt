// mote: check
// Aes128 on the ESP32-C3 in the simulator (docs/accel.md §4.5, §9):
// encrypt_ecb, decrypt_ecb and ctr against FIPS 197's Appendix B and C.1
// and SP 800-38A's F.5.1 and F.5.2 (CTR-AES128, decrypted in two pieces of
// 16 and 48 bytes), then the engine against the software (aes128.new,
// encrypt_block, decrypt_block, ctr_xor) on 64 keys, both ways, and on CTR
// over every length from 0 to 100 bytes. Out on UART0's GPIO21: a P per
// vector (four) and the count of differences, 0. On the C3 the three calls
// are the AES accelerator's (aes128.run.sim); with [accel] aes128 =
// "software" the software's (soft/).
use hal.uart
use std.crypto.aes128

const B_IN: [u8; 16] = [0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d, 0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34]
const B_KEY: [u8; 16] = [0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c]
const B_OUT: [u8; 16] = [0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb, 0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32]
const C_OUT: [u8; 16] = [0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a]
const CTR0: [u8; 16] = [0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff]
const PLAIN: [u8; 64] = [
    0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
    0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
    0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
    0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10,
]
const CIPHER: [u8; 64] = [
    0x87, 0x4d, 0x61, 0x91, 0xb6, 0x20, 0xe3, 0x26, 0x1b, 0xef, 0x68, 0x64, 0x99, 0x0d, 0xb6, 0xce,
    0x98, 0x06, 0xf6, 0x6b, 0x79, 0x70, 0xfd, 0xff, 0x86, 0x17, 0x18, 0x7b, 0xb9, 0xff, 0xfd, 0xff,
    0x5a, 0xe4, 0xdf, 0x3e, 0xdb, 0xd5, 0xd3, 0x5e, 0x5b, 0x4f, 0x09, 0x02, 0x0d, 0xb0, 0x3e, 0xab,
    0x1e, 0x03, 0x1d, 0xda, 0x2f, 0xbe, 0x03, 0xd1, 0x79, 0x21, 0x70, 0xa0, 0xf3, 0x00, 0x9c, 0xee,
]

// FIPS 197 Appendix C.1's key 000102…0f and plaintext 00112233…ff.
static var C_KEY: [u8; 16] = [0; 16]
static var C_IN: [u8; 16] = [0; 16]
static var DATA: [u8; 100] = [0; 100]
static var COPY: [u8; 100] = [0; 100]

fn same(a: &[u8], b: &[u8]) -> bool {
    for i in 0..a.len() {
        if a[i] != b[i] { return false }
    }
    true
}

fn pf(ok: bool) -> u8 { if ok { b'P' } else { b'F' } }

fn appendix_b() -> u8 {
    var b = B_IN
    aes128.encrypt_ecb(&B_KEY, &mut b).block()
    let enc = same(&b, &B_OUT)
    aes128.decrypt_ecb(&B_KEY, &mut b).block()
    pf(enc && same(&b, &B_IN))
}

fn appendix_c1() -> u8 {
    for i in 0..16 {
        C_KEY[i] = i as u8
        C_IN[i] = (i * 17) as u8
    }
    var b = C_IN
    aes128.encrypt_ecb(&C_KEY, &mut b).block()
    let enc = same(&b, &C_OUT)
    aes128.decrypt_ecb(&C_KEY, &mut b).block()
    pf(enc && same(&b, &C_IN))
}

fn f51() -> u8 {
    var ctr = CTR0
    var d = PLAIN
    aes128.ctr(&B_KEY, &mut ctr, &mut d).block()
    pf(same(&d, &CIPHER))
}

fn f52() -> u8 {
    var ctr = CTR0
    var d = CIPHER
    aes128.ctr(&B_KEY, &mut ctr, &mut d[0..16]).block()
    aes128.ctr(&B_KEY, &mut ctr, &mut d[16..64]).block()
    pf(same(&d, &PLAIN))
}

// The engine against the software: 64 keys, a block each way, then CTR
// on every length up to 100 under key 0's counter.
fn against() -> u8 {
    var differ: u8 = 0
    var key: [u8; 16] = [0; 16]
    for k in 0..64 {
        for i in 0..16 {
            key[i] = (i *% 29 +% k *% 7 +% 1) as u8
        }
        let s = aes128.new(&key)
        var hw: [u8; 16] = [0; 16]
        var sw: [u8; 16] = [0; 16]
        for i in 0..16 {
            hw[i] = (k *% 13 +% i) as u8
            sw[i] = hw[i]
        }
        aes128.encrypt_ecb(&key, &mut hw).block()
        aes128.encrypt_block(&s, &mut sw)
        if !same(&hw, &sw) { differ += 1 }
        aes128.decrypt_ecb(&key, &mut hw).block()
        aes128.decrypt_block(&s, &mut sw)
        if !same(&hw, &sw) { differ += 1 }
    }
    let s = aes128.new(&key)
    for n in 0..101 {
        for i in 0..100 {
            DATA[i] = (i *% 7 +% n) as u8
            COPY[i] = DATA[i]
        }
        var c1 = CTR0
        var c2 = CTR0
        aes128.ctr(&key, &mut c1, &mut DATA[0..n]).block()
        aes128.ctr_xor(&s, &mut c2, &mut COPY[0..n])
        if !same(&DATA, &COPY) || !same(&c1, &c2) { differ += 1 }
    }
    differ
}

fn main() -> never {
    var tx = uart.tx(GPIO21, baud = 115200)
    tx.write(appendix_b()).block()
    tx.write(appendix_c1()).block()
    tx.write(f51()).block()
    tx.write(f52()).block()
    tx.write(against()).block()
    loop {}
}
