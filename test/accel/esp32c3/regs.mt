// mote: test
// The ESP32-C3's SHA and AES accelerators and its RNG at their registers
// (docs/sim_esp.md §13), values from the standards by hand.
//
// SHA: "abc" padded to one block (FIPS 180-4 §5.1.1), M_MEM's words its
// bytes in memory order, the first lowest: word 0 is 0x80636261 and word 15
// the length 24 in its top byte. START in mode 2 gives FIPS 180-4's
// SHA-256 example, ba7816bf … f20015ad, which H_MEM0 and H_MEM7 read with
// their bytes in memory order: 0xbf1678ba, 0xad1500f2; in mode 1 the
// SHA-224 example, 23097d22 … e36c9da7: 0x227d0923, H_MEM6 0xa79d6ce3.
// The 448-bit example over two blocks, the second by CONTINUE, gives
// 248d6a61 … 19db06c1: 0x616a8d24, H_MEM7 0xc106db19; and the same with
// another message hashed between its blocks and H_MEM written back.
// AES: FIPS 197 Appendix C.1, key 000102…0f, plaintext 00112233…ff,
// ciphertext 69c4e0d8 6a7b0430 d8cdb780 70b4c55a, each register's word
// its bytes in memory order, encrypted (mode 0) and decrypted (mode 4).
// RNG: RNG_DATA's first two words from the model's default seed,
// 0x4D6F7465, splitmix64's first two outputs' high halves, 0x71986dfb and
// 0xceff555d (worked out by a separate script from that definition).
// The clock and reset bits as the SVD's reset values leave them, and the
// registers of the DMA modes keep what is written.

const M448: [u8; 56] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"

fn sha_on() {
    SYSTEM_PERIP_CLK_EN1.crypto_sha_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_sha_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_hmac_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
}

fn aes_on() {
    SYSTEM_PERIP_CLK_EN1.crypto_aes_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_aes_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
}

fn m(k: u32, v: u32) {
    match k {
        0 => { SHA_M_MEM0 = v }
        1 => { SHA_M_MEM1 = v }
        2 => { SHA_M_MEM2 = v }
        3 => { SHA_M_MEM3 = v }
        4 => { SHA_M_MEM4 = v }
        5 => { SHA_M_MEM5 = v }
        6 => { SHA_M_MEM6 = v }
        7 => { SHA_M_MEM7 = v }
        8 => { SHA_M_MEM8 = v }
        9 => { SHA_M_MEM9 = v }
        10 => { SHA_M_MEM10 = v }
        11 => { SHA_M_MEM11 = v }
        12 => { SHA_M_MEM12 = v }
        13 => { SHA_M_MEM13 = v }
        14 => { SHA_M_MEM14 = v }
        _ => { SHA_M_MEM15 = v }
    }
}

fn abc_block() {
    m(0, 0x80636261)
    for k in 1..15 {
        m(k as u32, 0)
    }
    m(15, 0x18000000)
}

// The 448-bit message's first block: its 56 bytes, 0x80, zeros.
fn m448_first() {
    for k in 0..14 {
        let i = 4 * k
        m(k as u32, M448[i] as u32 | (M448[i + 1] as u32) << 8 | (M448[i + 2] as u32) << 16 | (M448[i + 3] as u32) << 24)
    }
    m(14, 0x80)
    m(15, 0)
}

// Its second: zeros and the length 448 = 0x1C0 in bytes 62 and 63.
fn m448_second() {
    for k in 0..15 {
        m(k as u32, 0)
    }
    m(15, 0xC0010000)
}

fn wait_sha() {
    while SHA_BUSY.state == 1 {}
}

#[test]
fn reset_values() {
    assert(SYSTEM_PERIP_CLK_EN1 as u32 == 0x200)
    assert(SYSTEM_PERIP_RST_EN1 as u32 == 0x1FE)
    sha_on()
    aes_on()
    assert(SHA_DATE as u32 == 0x20200616 && SHA_BUSY as u32 == 0)
    assert(AES_DATE as u32 == 0x20191210 && AES_STATE as u32 == 0)
}

#[test]
fn sha256_abc() {
    sha_on()
    SHA_MODE = 2
    assert(SHA_MODE as u32 == 2)
    abc_block()
    assert(SHA_M_MEM0 as u32 == 0x80636261)
    SHA_START = 1
    assert(SHA_BUSY.state == 1)
    wait_sha()
    assert(SHA_H_MEM0 as u32 == 0xbf1678ba && SHA_H_MEM7 as u32 == 0xad1500f2)
}

#[test]
fn sha224_abc() {
    sha_on()
    SHA_MODE = 1
    abc_block()
    SHA_START = 1
    wait_sha()
    assert(SHA_H_MEM0 as u32 == 0x227d0923 && SHA_H_MEM6 as u32 == 0xa79d6ce3)
}

#[test]
fn sha256_continue() {
    sha_on()
    SHA_MODE = 2
    m448_first()
    SHA_START = 1
    wait_sha()
    m448_second()
    SHA_CONTINUE = 1
    wait_sha()
    assert(SHA_H_MEM0 as u32 == 0x616a8d24 && SHA_H_MEM7 as u32 == 0xc106db19)
}

// A context switch: the state after the first block read out, another
// message hashed, the state written back and the second block continued.
#[test]
fn sha256_state_written_back() {
    sha_on()
    SHA_MODE = 2
    m448_first()
    SHA_START = 1
    wait_sha()
    let h0 = SHA_H_MEM0 as u32
    let h1 = SHA_H_MEM1 as u32
    let h2 = SHA_H_MEM2 as u32
    let h3 = SHA_H_MEM3 as u32
    let h4 = SHA_H_MEM4 as u32
    let h5 = SHA_H_MEM5 as u32
    let h6 = SHA_H_MEM6 as u32
    let h7 = SHA_H_MEM7 as u32
    abc_block()
    SHA_START = 1
    wait_sha()
    assert(SHA_H_MEM0 as u32 == 0xbf1678ba)
    SHA_H_MEM0 = h0
    SHA_H_MEM1 = h1
    SHA_H_MEM2 = h2
    SHA_H_MEM3 = h3
    SHA_H_MEM4 = h4
    SHA_H_MEM5 = h5
    SHA_H_MEM6 = h6
    SHA_H_MEM7 = h7
    assert(SHA_H_MEM0 as u32 == h0)
    m448_second()
    SHA_CONTINUE = 1
    wait_sha()
    assert(SHA_H_MEM0 as u32 == 0x616a8d24 && SHA_H_MEM7 as u32 == 0xc106db19)
}

#[test]
fn sha_kept_registers() {
    sha_on()
    SHA_T_STRING = 0x12345678
    SHA_T_LENGTH = 0x3F
    SHA_DMA_BLOCK_NUM = 5
    SHA_IRQ_ENA = 1
    SHA_CLEAR_IRQ = 1
    assert(SHA_T_STRING as u32 == 0x12345678 && SHA_T_LENGTH as u32 == 0x3F)
    assert(SHA_DMA_BLOCK_NUM as u32 == 5 && SHA_IRQ_ENA as u32 == 1)
}

fn aes_c1_key() {
    AES_KEY_0 = 0x03020100
    AES_KEY_1 = 0x07060504
    AES_KEY_2 = 0x0b0a0908
    AES_KEY_3 = 0x0f0e0d0c
}

fn aes_wait() {
    while AES_STATE.state != 0 {}
}

#[test]
fn aes128_c1() {
    aes_on()
    aes_c1_key()
    assert(AES_KEY_0 as u32 == 0x03020100)
    AES_MODE = 0
    AES_TEXT_IN_0 = 0x33221100
    AES_TEXT_IN_1 = 0x77665544
    AES_TEXT_IN_2 = 0xbbaa9988
    AES_TEXT_IN_3 = 0xffeeddcc
    assert(AES_TEXT_IN_3 as u32 == 0xffeeddcc)
    AES_TRIGGER = 1
    assert(AES_STATE.state == 1)
    aes_wait()
    assert(AES_TEXT_OUT_0 as u32 == 0xd8e0c469 && AES_TEXT_OUT_1 as u32 == 0x30047b6a)
    assert(AES_TEXT_OUT_2 as u32 == 0x80b7cdd8 && AES_TEXT_OUT_3 as u32 == 0x5ac5b470)
    AES_MODE = 4
    assert(AES_MODE as u32 == 4)
    AES_TEXT_IN_0 = 0xd8e0c469
    AES_TEXT_IN_1 = 0x30047b6a
    AES_TEXT_IN_2 = 0x80b7cdd8
    AES_TEXT_IN_3 = 0x5ac5b470
    AES_TRIGGER = 1
    aes_wait()
    assert(AES_TEXT_OUT_0 as u32 == 0x33221100 && AES_TEXT_OUT_3 as u32 == 0xffeeddcc)
}

#[test]
fn aes_kept_registers() {
    aes_on()
    AES_IV_MEM0 = 0x01020304
    AES_T0_MEM3 = 0x0A0B0C0D
    AES_BLOCK_MODE = 4
    AES_REMAINDER_BIT_NUM = 0x7F
    AES_INT_ENA = 1
    AES_INT_CLEAR = 1
    AES_ENDIAN = 0
    AES_DMA_ENABLE = 0
    AES_TRIGGER = 0
    assert(AES_IV_MEM0 as u32 == 0x01020304 && AES_T0_MEM3 as u32 == 0x0A0B0C0D)
    assert(AES_BLOCK_MODE as u32 == 4 && AES_REMAINDER_BIT_NUM as u32 == 0x7F)
    assert(AES_INT_ENA as u32 == 1 && AES_ENDIAN as u32 == 0 && AES_DMA_ENABLE as u32 == 0)
    assert(AES_STATE as u32 == 0)
}

#[test]
fn rng_default_seed() {
    assert(APB_CTRL_RND_DATA as u32 == 0x71986dfb)
    assert(APB_CTRL_RND_DATA as u32 == 0xceff555d)
}
