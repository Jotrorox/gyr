// std.crypto.aes128: AES-128 (FIPS 197), the accelerated trait Aes128 and
// its software implementation (docs/accel.md §3).
//
//     use std.crypto.aes128
//     await aes128.encrypt_ecb(&key, &mut block)       // one block, ECB
//     await aes128.decrypt_ecb(&key, &mut block)
//     await aes128.ctr(&key, &mut counter, &mut data)  // CTR (SP 800-38A §6.5)
//
// The modes: single blocks (ECB of one block, the cipher itself) and CTR,
// which encrypts and decrypts alike and advances the counter block by one
// per block, big-endian. No CBC, no GCM, no AES-256 yet. The software
// version is table-driven (the S-box and its inverse, 512 bytes of flash)
// and not constant-time: a lookup's address depends on the key.
//
// encrypt_ecb, decrypt_ecb and ctr are what the compiler resolves: on a
// part whose manifest lists an engine for "aes128" they reach that engine
// in hal.accel (none of the parts in the tree has one yet).

// The accelerated trait this module holds (docs/accel.md §2).
pub const ACCEL: Str = "aes128"

// What a driver generic over the implementation is written against.
pub trait Aes128 {
    async fn set_key(&mut self, key: &[u8; 16])
    async fn encrypt(&mut self, block: &mut [u8; 16])
    async fn decrypt(&mut self, block: &mut [u8; 16])
}

// The S-box (FIPS 197 figure 7) and its inverse (figure 14).
const SBOX: [u8; 256] in flash = [
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
]

const INV: [u8; 256] in flash = [
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
]

// The software implementation: the key schedule, eleven round keys.
pub struct Soft {
    rk: [u8; 176],
}

// Multiplication by x in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1.
fn xtime(a: u8) -> u8 {
    if a & 0x80 != 0 { (a << 1) ^ 0x1b } else { a << 1 }
}

// The key expansion (FIPS 197 §5.2).
pub fn expand(s: &mut Soft, key: &[u8; 16]) {
    for i in 0..16 {
        s.rk[i] = key[i]
    }
    var rcon: u8 = 1
    for i in 4..44 {
        var t0 = s.rk[i * 4 - 4]
        var t1 = s.rk[i * 4 - 3]
        var t2 = s.rk[i * 4 - 2]
        var t3 = s.rk[i * 4 - 1]
        if i & 3 == 0 {
            let r = t0
            t0 = SBOX[t1 as usize] ^ rcon
            t1 = SBOX[t2 as usize]
            t2 = SBOX[t3 as usize]
            t3 = SBOX[r as usize]
            rcon = xtime(rcon)
        }
        s.rk[i * 4] = s.rk[i * 4 - 16] ^ t0
        s.rk[i * 4 + 1] = s.rk[i * 4 - 15] ^ t1
        s.rk[i * 4 + 2] = s.rk[i * 4 - 14] ^ t2
        s.rk[i * 4 + 3] = s.rk[i * 4 - 13] ^ t3
    }
}

pub fn new(key: &[u8; 16]) -> Soft {
    var s = Soft { rk: [0; 176] }
    expand(&mut s, key)
    s
}

fn add_round_key(s: &Soft, b: &mut [u8; 16], round: usize) {
    for i in 0..16 {
        b[i] = b[i] ^ s.rk[(round & 15) * 16 + i]
    }
}

// MixColumns (FIPS 197 §5.1.3) over the four columns.
fn mix(b: &mut [u8; 16]) {
    for c in 0..4 {
        let a0 = b[c * 4]
        let a1 = b[c * 4 + 1]
        let a2 = b[c * 4 + 2]
        let a3 = b[c * 4 + 3]
        let all = a0 ^ a1 ^ a2 ^ a3
        b[c * 4] = a0 ^ all ^ xtime(a0 ^ a1)
        b[c * 4 + 1] = a1 ^ all ^ xtime(a1 ^ a2)
        b[c * 4 + 2] = a2 ^ all ^ xtime(a2 ^ a3)
        b[c * 4 + 3] = a3 ^ all ^ xtime(a3 ^ a0)
    }
}

// The cipher (FIPS 197 §5.1) over one block: the state is the block,
// column by column.
pub fn encrypt_block(s: &Soft, b: &mut [u8; 16]) {
    add_round_key(s, b, 0)
    for round in 1..11 {
        // SubBytes
        for i in 0..16 {
            b[i] = SBOX[b[i] as usize]
        }
        // ShiftRows: row r moves r columns to the left
        var t = b[1]
        b[1] = b[5]
        b[5] = b[9]
        b[9] = b[13]
        b[13] = t
        t = b[2]
        b[2] = b[10]
        b[10] = t
        t = b[6]
        b[6] = b[14]
        b[14] = t
        t = b[15]
        b[15] = b[11]
        b[11] = b[7]
        b[7] = b[3]
        b[3] = t
        // MixColumns, in every round but the last
        if round != 10 { mix(b) }
        add_round_key(s, b, round)
    }
}

// The inverse cipher (FIPS 197 §5.3).
pub fn decrypt_block(s: &Soft, b: &mut [u8; 16]) {
    add_round_key(s, b, 10)
    for k in 0..10 {
        let round = 9 - k
        // InvShiftRows: row r moves r columns to the right
        var t = b[13]
        b[13] = b[9]
        b[9] = b[5]
        b[5] = b[1]
        b[1] = t
        t = b[2]
        b[2] = b[10]
        b[10] = t
        t = b[6]
        b[6] = b[14]
        b[14] = t
        t = b[3]
        b[3] = b[7]
        b[7] = b[11]
        b[11] = b[15]
        b[15] = t
        // InvSubBytes
        for i in 0..16 {
            b[i] = INV[b[i] as usize]
        }
        add_round_key(s, b, round)
        // InvMixColumns, in every round but the last: the column times
        // {0e, 0b, 0d, 09} is MixColumns after a step that multiplies it
        // by {05, 00, 04, 00}
        if round != 0 {
            for c in 0..4 {
                let u = xtime(xtime(b[c * 4] ^ b[c * 4 + 2]))
                let v = xtime(xtime(b[c * 4 + 1] ^ b[c * 4 + 3]))
                b[c * 4] = b[c * 4] ^ u
                b[c * 4 + 1] = b[c * 4 + 1] ^ v
                b[c * 4 + 2] = b[c * 4 + 2] ^ u
                b[c * 4 + 3] = b[c * 4 + 3] ^ v
            }
            mix(b)
        }
    }
}

// CTR (SP 800-38A §6.5) over data, in place: each block of data is xored
// with the cipher of the counter block, which then counts up by one as a
// 128-bit big-endian number. counter is left at the next block's value,
// so a message may be passed in pieces of whole blocks.
pub fn ctr_xor(s: &Soft, counter: &mut [u8; 16], data: &mut [u8]) {
    var ks: [u8; 16] = [0; 16]
    var at: usize = 16
    for i in 0..data.len() {
        if at == 16 {
            for j in 0..16 {
                ks[j] = counter[j]
            }
            encrypt_block(s, &mut ks)
            var k: usize = 16
            while k != 0 {
                k -= 1
                counter[k & 15] = counter[k & 15] +% 1
                if counter[k & 15] != 0 { break }
            }
            at = 0
        }
        data[i] = data[i] ^ ks[at & 15]
        at = (at & 15) + 1
    }
}

// The trait's methods on Soft: each completes before its first poll returns.
pub async fn set_key(s: &mut Soft, key: &[u8; 16]) { expand(s, key) }

pub async fn encrypt(s: &mut Soft, block: &mut [u8; 16]) { encrypt_block(s, block) }

pub async fn decrypt(s: &mut Soft, block: &mut [u8; 16]) { decrypt_block(s, block) }

// The key in RAM, so that what follows is compiled once, wherever the
// caller keeps its key.
fn copy_key(key: &[u8; 16]) -> [u8; 16] {
    var k: [u8; 16] = [0; 16]
    for i in 0..16 {
        k[i] = key[i]
    }
    k
}

// The work of the three calls below, in one function they share, so that
// it stays a call: its frame, the schedule expanded in place (176 bytes),
// is on the stack while it runs, once, and never in a task's state (an
// async caller would hold a copy of each, docs/passes.md §9.1). mode 0
// encrypts the block, 1 decrypts it, 2 runs CTR over data with block the
// counter.
fn keyed(k: &mut [u8; 16], block: &mut [u8; 16], data: &mut [u8], mode: u8) {
    var s = Soft { rk: [0; 176] }
    expand(&mut s, k)
    if mode == 0 {
        encrypt_block(&s, block)
    } else if mode == 1 {
        decrypt_block(&s, block)
    } else {
        ctr_xor(&s, block, data)
    }
}

// One block under key, and back: the calls the compiler resolves
// (docs/accel.md §2).
#[accel]
pub async fn encrypt_ecb(key: &[u8; 16], block: &mut [u8; 16]) {
    var k = copy_key(key)
    var none: [u8; 0] = []
    keyed(&mut k, block, &mut none, 0)
}

#[accel]
pub async fn decrypt_ecb(key: &[u8; 16], block: &mut [u8; 16]) {
    var k = copy_key(key)
    var none: [u8; 0] = []
    keyed(&mut k, block, &mut none, 1)
}

// CTR over data under key, counter advanced past it.
#[accel]
pub async fn ctr(key: &[u8; 16], counter: &mut [u8; 16], data: &mut [u8]) {
    var k = copy_key(key)
    keyed(&mut k, counter, data, 2)
}
