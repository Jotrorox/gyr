// hal.accel.esp32c3_sha: the ESP32-C3's SHA accelerator as the engine of
// std.crypto.sha256 (docs/accel.md §4.4). The block (TRM v1.1, chapter
// "SHA Accelerator", its typical SHA mode; the registers as regs.mt has
// them from Espressif's SVD, at 0x6003B000) runs the compression function
// over the 16 words of M_MEM: START from the mode's initial value, CONTINUE
// from the state H_MEM holds, SHA_BUSY set meanwhile. Padding is the
// program's. M_MEM's words are the message's bytes in memory order, the
// first in the low byte, and H_MEM read as words is the digest in memory
// order (ESP-IDF's sha_ll.h writes and reads them with plain word copies).
//
// The engine is fed by the core, a block at a time, and polls SHA_BUSY:
// no interrupt and no DMA, so hash() never suspends. Its DMA mode, which
// would let the core sleep through a long message, needs the GDMA and the
// C3's interrupts (docs/accel.md §4.4).
//
// The engine owns the block: claim() claims SHA_ENGINE once per program,
// so a second user of it is refused as a second claim of a pin is.

use hal.device as dev

// SHA_MODE's SHA-256.
const MODE_SHA256: u32 = 2

// The engine: nothing but the claim.
pub affine struct Sha { z: () }

// Claims the engine (SHA_ENGINE of the manifest), once per program, and
// clocks the block and takes it out of reset: its own reset and the
// digital signature's and the HMAC's, which hold it too (ESP-IDF's
// periph_ctrl).
#[claim(e)]
pub fn claim(e: dev.Engine) -> Sha {
    SYSTEM_PERIP_CLK_EN1.crypto_sha_clk_en = 1
    SYSTEM_PERIP_RST_EN1.crypto_sha_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_hmac_rst = 0
    SYSTEM_PERIP_RST_EN1.crypto_ds_rst = 0
    Sha { z: () }
}

fn idle() {
    while SHA_BUSY.state == 1 {}
}

// Four bytes of b from at, the first lowest: a word of M_MEM.
fn le(b: &[u8; 64], at: usize) -> u32 {
    b[at & 63] as u32 | (b[(at + 1) & 63] as u32) << 8 | (b[(at + 2) & 63] as u32) << 16 |
        (b[(at + 3) & 63] as u32) << 24
}

// A block into M_MEM, and its compression started: from the initial
// value for the message's first block, else from the state.
fn block(b: &[u8; 64], first: bool) {
    idle()
    SHA_M_MEM0 = le(b, 0)
    SHA_M_MEM1 = le(b, 4)
    SHA_M_MEM2 = le(b, 8)
    SHA_M_MEM3 = le(b, 12)
    SHA_M_MEM4 = le(b, 16)
    SHA_M_MEM5 = le(b, 20)
    SHA_M_MEM6 = le(b, 24)
    SHA_M_MEM7 = le(b, 28)
    SHA_M_MEM8 = le(b, 32)
    SHA_M_MEM9 = le(b, 36)
    SHA_M_MEM10 = le(b, 40)
    SHA_M_MEM11 = le(b, 44)
    SHA_M_MEM12 = le(b, 48)
    SHA_M_MEM13 = le(b, 52)
    SHA_M_MEM14 = le(b, 56)
    SHA_M_MEM15 = le(b, 60)
    if first { SHA_START = 1 } else { SHA_CONTINUE = 1 }
}

fn word(out: &mut [u8; 32], at: usize, v: u32) {
    out[at & 28] = v as u8
    out[(at & 28) + 1] = (v >> 8) as u8
    out[(at & 28) + 2] = (v >> 16) as u8
    out[(at & 28) + 3] = (v >> 24) as u8
}

// count bytes of buf to the block, count < 64 the message's last, with
// first for its first block and n its length. The last is padded (a 1 bit,
// zeros, the length in bits as 64 bits) into one block, or two when fewer
// than nine bytes are free, and then out is the digest. Called from two
// places, so that it stays one function, whatever the message's place.
fn feed(buf: &mut [u8; 64], count: usize, n: usize, first: bool, out: &mut [u8; 32]) {
    if count == 64 {
        block(buf, first)
        return
    }
    buf[count & 63] = 0x80
    var later = first
    if count >= 56 {
        block(buf, first)
        later = false
        for i in 0..64 {
            buf[i] = 0
        }
    }
    let len = n as u32
    buf[59] = (len >> 29) as u8
    buf[60] = (len >> 21) as u8
    buf[61] = (len >> 13) as u8
    buf[62] = (len >> 5) as u8
    buf[63] = (len << 3) as u8
    block(buf, later)
    idle()
    word(out, 0, SHA_H_MEM0 as u32)
    word(out, 4, SHA_H_MEM1 as u32)
    word(out, 8, SHA_H_MEM2 as u32)
    word(out, 12, SHA_H_MEM3 as u32)
    word(out, 16, SHA_H_MEM4 as u32)
    word(out, 20, SHA_H_MEM5 as u32)
    word(out, 24, SHA_H_MEM6 as u32)
    word(out, 28, SHA_H_MEM7 as u32)
}

// The 64 bytes of data from at into buf, zeros past its end: the one
// piece of the engine whose instances differ by where data is.
fn fill(buf: &mut [u8; 64], data: &[u8], at: usize) {
    for i in 0..64 {
        buf[i] = if at + i < data.len() { data[at + i] } else { 0 }
    }
}

// The SHA-256 of data on the block: each whole block copied into a buffer
// and fed, then the rest, zeros after it, fed as the last. A plain
// function, so that the buffer is on the stack while it runs and never in
// a task's state (docs/accel.md §5).
pub fn digest_of(e: &mut Sha, data: &[u8]) -> [u8; 32] {
    SHA_MODE = MODE_SHA256
    let n = data.len()
    var buf: [u8; 64] = [0; 64]
    var out: [u8; 32] = [0; 32]
    var at: usize = 0
    while n - at >= 64 {
        fill(&mut buf, data, at)
        feed(&mut buf, 64, n, at == 0, &mut out)
        at += 64
    }
    fill(&mut buf, data, at)
    feed(&mut buf, n - at, n, at == 0, &mut out)
    out
}

// std.crypto.sha256's Sha256 on the engine: the SHA-256 of data.
pub async fn digest(e: &mut Sha, data: &[u8]) -> [u8; 32] { digest_of(e, data) }

// What std.crypto.sha256's hash() resolves to on the ESP32-C3.
#[accel]
pub async fn hash(data: &[u8]) -> [u8; 32] {
    var e = claim(SHA_ENGINE)
    let d = digest_of(&mut e, data)
    e.leak()
    d
}
