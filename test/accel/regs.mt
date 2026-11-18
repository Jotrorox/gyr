// mote: test --target rp2350
// The RP2350's SHA-256 block and TRNG at their registers (docs/sim_rp2.md
// §14). SHA-256: "abc" padded to one block (FIPS 180-4 §5.1.1) written as
// words, as bytes and as halfwords, with BSWAP (the reset value) and
// without, gives SUM0 = 0xba7816bf, SUM7 = 0xf20015ad (FIPS 180-4's
// example); a seventeenth write while the block runs sets
// ERR_WDATA_NOT_RDY, which a 1 clears; fields written through the CSR's
// atomic aliases. TRNG:
// as the boot ROM leaves it (docs/sim_rp2.md §14.2: out of reset, the
// source stopped, SAMPLE_CNT1 0, the checks bypassed, a whole sample whose
// EHR_DATA0 and EHR_DATA5 are splitmix64's first and sixth outputs' high
// halves from the seed 0x626F6F74, "boot": 0xa93cf28c and 0xacb15672, and
// none after it); after a reset through RESETS the reset values, the
// registers a program writes, no sample before the source is on, and the
// model's sequence from its default seed, 0x4D6F7465 ("Mote"): EHR_DATA0
// and EHR_DATA5 of the first sample are splitmix64's first and sixth
// outputs' high halves, 0x71986dfb and 0x3a9f6e53. Each value worked out
// by a separate script from that definition.

use hal.dma

reg SHA_CSR @0x400F8000 : bits(u32) { start: 1, wdata_rdy: 1, sum_vld: 1, _: 1, err: 1, _: 3, dma_size: 2, _: 2, bswap: 1, _: 19 }
reg SHA_WDATA @0x400F8004 : u32
reg SHA_SUM0 @0x400F8008 : u32 access ro
reg SHA_SUM7 @0x400F8024 : u32 access ro

static var BLOCK: [u8; 64] = [0; 64]

reg TRNG_RNG_IMR @0x400F0100 : u32
reg TRNG_RNG_ISR @0x400F0104 : u32
reg TRNG_RNG_ICR @0x400F0108 : u32
reg TRNG_CONFIG @0x400F010C : u32
reg TRNG_VALID @0x400F0110 : u32 access ro
reg TRNG_EHR0 @0x400F0114 : u32 access ro
reg TRNG_EHR1 @0x400F0118 : u32 access ro
reg TRNG_EHR2 @0x400F011C : u32 access ro
reg TRNG_EHR3 @0x400F0120 : u32 access ro
reg TRNG_EHR4 @0x400F0124 : u32 access ro
reg TRNG_EHR5 @0x400F0128 : u32 access ro
reg TRNG_SOURCE @0x400F012C : u32
reg TRNG_SAMPLE @0x400F0130 : u32
reg TRNG_DEBUG @0x400F0138 : u32
reg TRNG_SWRESET @0x400F0140 : u32
reg TRNG_BUSY @0x400F01B8 : u32 access ro
reg TRNG_VERSION @0x400F01C0 : u32 access ro

const START: u32 = 1
const RDY: u32 = 2
const VLD: u32 = 4
const ERR: u32 = 16
const BSWAP: u32 = 1 << 12

// The padded block of "abc": the message, 0x80, zeros, the length 24.
fn block_byte(i: u32) -> u8 {
    if i == 0 { 0x61 } else if i == 1 { 0x62 } else if i == 2 { 0x63 } else if i == 3 { 0x80 } else if i == 63 { 24 } else { 0 }
}

// Word k as the message has it, most significant byte first.
fn be_word(k: u32) -> u32 {
    (block_byte(4 * k) as u32) << 24 | (block_byte(4 * k + 1) as u32) << 16 | (block_byte(4 * k + 2) as u32) << 8 | block_byte(4 * k + 3) as u32
}

// The same with its first byte lowest, as the bus assembles bytes.
fn le_word(k: u32) -> u32 {
    (block_byte(4 * k + 3) as u32) << 24 | (block_byte(4 * k + 2) as u32) << 16 | (block_byte(4 * k + 1) as u32) << 8 | block_byte(4 * k) as u32
}

fn sha_on() {
    RESETS_RESET.sha256 = 0
    while RESETS_RESET_DONE.sha256 == 0 {}
}

fn digest_ok() -> bool {
    while SHA_CSR as u32 & VLD == 0 {}
    SHA_SUM0 as u32 == 0xba7816bf && SHA_SUM7 as u32 == 0xf20015ad
}

#[test]
fn sha_words_bswap() {
    sha_on()
    assert(SHA_CSR as u32 == BSWAP | 2 << 8 | RDY | VLD)
    SHA_CSR = START | BSWAP | 2 << 8
    var k: u32 = 0
    while k < 16 {
        while SHA_CSR as u32 & RDY == 0 {}
        SHA_WDATA = le_word(k)
        k += 1
    }
    assert(SHA_CSR as u32 & (RDY | VLD) == 0)
    assert(digest_ok())
}

#[test]
fn sha_words_plain() {
    sha_on()
    SHA_CSR = START | 2 << 8
    var k: u32 = 0
    while k < 16 {
        SHA_WDATA = be_word(k)
        k += 1
    }
    assert(digest_ok())
}

// Bytes and halfwords by DMA from a buffer, paced by the block's DREQ
// (54), as hal.accel.rp2350_sha256 feeds it.
fn by_dma(size: u32, count: u32) -> bool {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    var b = dma.buffer(&mut BLOCK)
    var i: u32 = 0
    while i < 64 {
        b.set(i, block_byte(i))
        i += 1
    }
    SHA_CSR = START | BSWAP | size << 8
    DMA_CH0_READ_ADDR = b.addr()
    DMA_CH0_WRITE_ADDR = 0x400F8004
    DMA_CH0_TRANS_COUNT = count
    DMA_CH0_CTRL_TRIG = dma_ctrl(size, true, false, DREQ_SHA256 as u32, 0)
    while dma_busy<0>() {}
    b.leak()
    digest_ok()
}

#[test]
fn sha_bytes_and_halfwords() {
    sha_on()
    assert(by_dma(0, 64))
    assert(by_dma(1, 32))
}

#[test]
fn sha_not_ready() {
    sha_on()
    SHA_CSR = START | 2 << 8
    var k: u32 = 0
    while k < 16 {
        SHA_WDATA = be_word(k)
        k += 1
    }
    SHA_WDATA = 0   // the block is running: lost, and flagged
    assert(SHA_CSR as u32 & ERR != 0)
    assert(digest_ok())
    SHA_CSR = ERR | 2 << 8
    assert(SHA_CSR as u32 & ERR == 0)
}

// A field written alone goes through the CSR's set and clear aliases.
#[test]
fn sha_fields() {
    sha_on()
    SHA_CSR.bswap = 0
    assert(SHA_CSR as u32 & BSWAP == 0 && SHA_CSR.dma_size == 2)
    SHA_CSR.dma_size = 1
    SHA_CSR.bswap = 1
    assert(SHA_CSR as u32 & (BSWAP | 3 << 8) == BSWAP | 1 << 8)
}

// The TRNG from reset: the boot ROM left it released (trng_boot).
fn trng_on() {
    RESETS_RESET.trng = 1
    RESETS_RESET.trng = 0
    while RESETS_RESET_DONE.trng == 0 {}
}

#[test]
fn trng_boot() {
    assert(RESETS_RESET.trng == 0 && RESETS_RESET.sha256 == 0 && RESETS_RESET.sysinfo == 0)
    assert(TRNG_SOURCE as u32 == 0 && TRNG_SAMPLE as u32 == 0 && TRNG_DEBUG as u32 == 0xE)
    assert(TRNG_CONFIG as u32 == 0 && TRNG_RNG_ISR as u32 == 1 && TRNG_VALID as u32 == 1)
    assert(TRNG_EHR0 as u32 == 0xa93cf28c)
    assert(TRNG_EHR5 as u32 == 0xacb15672)   // the last: a sample would start, but the source is off
    TRNG_RNG_ICR = 0xF
    assert(TRNG_VALID as u32 == 0 && TRNG_BUSY as u32 == 0 && TRNG_EHR0 as u32 == 0)
}

#[test]
fn trng_registers() {
    trng_on()
    assert(TRNG_RNG_IMR as u32 == 0xF && TRNG_RNG_ISR as u32 == 0 && TRNG_VERSION as u32 == 0)
    assert(TRNG_SAMPLE as u32 == 0xFFFF && TRNG_SOURCE as u32 == 0 && TRNG_BUSY as u32 == 0)
    TRNG_RNG_IMR = 0xE
    TRNG_CONFIG = 2
    TRNG_SAMPLE = 8
    assert(TRNG_RNG_IMR as u32 == 0xE && TRNG_CONFIG as u32 == 2 && TRNG_SAMPLE as u32 == 8)
    assert(TRNG_VALID as u32 == 0 && TRNG_EHR0 as u32 == 0)   // the source is off
    TRNG_SOURCE = 1
    assert(TRNG_BUSY as u32 == 1 && TRNG_SOURCE as u32 == 1)
    TRNG_SOURCE = 0
    assert(TRNG_BUSY as u32 == 0)
    TRNG_DEBUG = 0xFF
    assert(TRNG_DEBUG as u32 == 0xE)
    TRNG_SWRESET = 1
    assert(TRNG_RNG_IMR as u32 == 0xF && TRNG_SAMPLE as u32 == 0xFFFF && TRNG_CONFIG as u32 == 0)
    assert(TRNG_DEBUG as u32 == 0)
}

#[test]
fn trng_sequence() {
    trng_on()
    TRNG_SAMPLE = 4
    TRNG_RNG_IMR = 0xE   // EHR_VALID's interrupt unmasked: the line rises
    TRNG_SOURCE = 1
    while TRNG_VALID as u32 == 0 {}
    assert(TRNG_RNG_ISR as u32 & 1 == 1)
    assert(TRNG_EHR0 as u32 == 0x71986dfb)
    let w1 = TRNG_EHR1 as u32
    let w2 = TRNG_EHR2 as u32
    let w3 = TRNG_EHR3 as u32
    let w4 = TRNG_EHR4 as u32
    assert(TRNG_EHR5 as u32 == 0x3a9f6e53)   // the last: the next sample starts
    assert(TRNG_VALID as u32 == 0 && w1 != w2 && w3 != w4)
    TRNG_RNG_ICR = 1
    while TRNG_VALID as u32 == 0 {}
    assert(TRNG_EHR5 as u32 != 0x3a9f6e53)
}
