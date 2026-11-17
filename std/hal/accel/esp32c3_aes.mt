// hal.accel.esp32c3_aes: the ESP32-C3's AES accelerator as the engine of
// std.crypto.aes128 (docs/accel.md §4.5). The block (TRM v1.1, chapter
// "AES Accelerator", its typical AES mode; the registers as regs.mt has
// them from Espressif's SVD, at 0x6003A000) takes the key in KEY_0..3,
// the block in TEXT_IN_0..3 and AES_MODE (0: AES-128 encryption, 4: its
// decryption), runs when TRIGGER is written and leaves AES_STATE at 0 with
// the result in TEXT_OUT_0..3. Each register's word holds four bytes in
// memory order, the first lowest (ESP-IDF's aes_ll.h copies the key and
// the blocks as words); AES_ENDIAN stays at its reset value.
//
// The engine is fed by the core and polls AES_STATE: no interrupt and no
// DMA, so its calls never suspend. CTR runs on the block's ECB, a counter
// block at a time, with the counter counted up here (SP 800-38A §6.5, as
// the software's ctr_xor). The block's DMA modes (its own CTR among them)
// need the GDMA and the C3's interrupts (docs/accel.md §4.5).
//
// The engine owns the block: claim() claims AES_ENGINE once per program.

use hal.device as dev

const MODE_ENCRYPT: u32 = 0
const MODE_DECRYPT: u32 = 4

// The engine: nothing but the claim.
pub affine struct Aes { z: () }

// Claims the engine (AES_ENGINE of the manifest), once per program, and
// clocks the block and takes it out of reset: its own reset and the
// digital signature's, which holds it too (ESP-IDF's periph_ctrl).
#[claim(e)]
pub fn claim(e: dev.Engine) -> Aes {
    SYSTEM_PERIP_CLK_EN1.crypto_aes_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_aes_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
    AES_DMA_ENABLE = 0
    Aes { z: () }
}

fn le(b: &[u8; 16], at: usize) -> u32 {
    b[at & 15] as u32 | (b[(at + 1) & 15] as u32) << 8 | (b[(at + 2) & 15] as u32) << 16 |
        (b[(at + 3) & 15] as u32) << 24
}

fn put(b: &mut [u8; 16], at: usize, v: u32) {
    b[at & 15] = v as u8
    b[(at + 1) & 15] = (v >> 8) as u8
    b[(at + 2) & 15] = (v >> 16) as u8
    b[(at + 3) & 15] = (v >> 24) as u8
}

fn key_in(key: &[u8; 16], mode: u32) {
    while AES_STATE.state != 0 {}
    AES_MODE = mode
    AES_KEY_0 = le(key, 0)
    AES_KEY_1 = le(key, 4)
    AES_KEY_2 = le(key, 8)
    AES_KEY_3 = le(key, 12)
}

// One block through the cipher the key and mode set, in place.
fn run(b: &mut [u8; 16]) {
    AES_TEXT_IN_0 = le(b, 0)
    AES_TEXT_IN_1 = le(b, 4)
    AES_TEXT_IN_2 = le(b, 8)
    AES_TEXT_IN_3 = le(b, 12)
    AES_TRIGGER = 1
    while AES_STATE.state != 0 {}
    put(b, 0, AES_TEXT_OUT_0 as u32)
    put(b, 4, AES_TEXT_OUT_1 as u32)
    put(b, 8, AES_TEXT_OUT_2 as u32)
    put(b, 12, AES_TEXT_OUT_3 as u32)
}

// One block under key on the block, encrypted, or decrypted with decrypt.
pub fn ecb(e: &mut Aes, key: &[u8; 16], block: &mut [u8; 16], decrypt: bool) {
    key_in(key, if decrypt { MODE_DECRYPT } else { MODE_ENCRYPT })
    var b: [u8; 16] = [0; 16]
    for i in 0..16 {
        b[i] = block[i]
    }
    run(&mut b)
    for i in 0..16 {
        block[i] = b[i]
    }
}

// CTR over data under key on the block, counter left at the next block.
pub fn ctr_xor(e: &mut Aes, key: &[u8; 16], counter: &mut [u8; 16], data: &mut [u8]) {
    key_in(key, MODE_ENCRYPT)
    var ks: [u8; 16] = [0; 16]
    var at: usize = 16
    for i in 0..data.len() {
        if at == 16 {
            for j in 0..16 {
                ks[j] = counter[j]
            }
            run(&mut ks)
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

// The work of the three calls below, in one function they share, so that
// the engine is claimed at one site in the program (docs/accel.md §4):
// mode 0 encrypts the block, 1 decrypts it, 2 runs CTR over data with
// block the counter.
fn keyed(key: &[u8; 16], block: &mut [u8; 16], data: &mut [u8], mode: u8) {
    var e = claim(AES_ENGINE)
    if mode == 2 {
        ctr_xor(&mut e, key, block, data)
    } else {
        ecb(&mut e, key, block, mode == 1)
    }
    e.leak()
}

// What std.crypto.aes128's three resolved calls become on the ESP32-C3.
#[accel]
pub async fn encrypt_ecb(key: &[u8; 16], block: &mut [u8; 16]) {
    var none: [u8; 0] = []
    keyed(key, block, &mut none, 0)
}

#[accel]
pub async fn decrypt_ecb(key: &[u8; 16], block: &mut [u8; 16]) {
    var none: [u8; 0] = []
    keyed(key, block, &mut none, 1)
}

#[accel]
pub async fn ctr(key: &[u8; 16], counter: &mut [u8; 16], data: &mut [u8]) {
    keyed(key, counter, data, 2)
}
