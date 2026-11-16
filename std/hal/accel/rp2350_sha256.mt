// hal.accel.rp2350_sha256: the RP2350's SHA-256 accelerator as the engine
// of std.crypto.sha256 (docs/accel.md §4.1). The block (datasheet §12.13,
// "SHA-256 accelerator"; the registers as the pico-sdk's
// hardware/regs/sha256.h gives them) takes the message through WDATA and
// runs the compression function over each 64 bytes; padding is the
// program's. A DMA channel, paced by the block's DREQ, feeds it the whole
// blocks of the message where they lie and then the padded tail from a
// buffer of the engine's; the task sleeps until the channel's interrupt.
//
// The engine owns the block's registers, the part's last DMA channel and
// its tail buffer: claim() claims SHA256 and DMA15, each once per program,
// so two users of the engine, or a program that takes DMA15 for itself,
// are refused as two claims of a pin are.

use exec.event
use hal.device as dev
use hal.dma
use hal.dma.irq as dmairq
use hal.traits as tr
use hal.traits.DmaBuf

// CSR: START (bit 0, self-clearing: the sum back to its initial value),
// WDATA_RDY (1), SUM_VLD (2), ERR_WDATA_NOT_RDY (4, write 1 to clear),
// DMA_SIZE (9:8: 0 bytes, 1 halfwords, 2 words) and BSWAP (12: the bytes
// of a word, assembled first byte lowest, are the message's in that
// order). WDATA takes a byte, a halfword or a word, by the store's size.
reg SHA256_CSR @0x400F8000 : u32
reg SHA256_WDATA @0x400F8004 : u32
reg SHA256_SUM0 @0x400F8008 : u32 access ro
reg SHA256_SUM1 @0x400F800C : u32 access ro
reg SHA256_SUM2 @0x400F8010 : u32 access ro
reg SHA256_SUM3 @0x400F8014 : u32 access ro
reg SHA256_SUM4 @0x400F8018 : u32 access ro
reg SHA256_SUM5 @0x400F801C : u32 access ro
reg SHA256_SUM6 @0x400F8020 : u32 access ro
reg SHA256_SUM7 @0x400F8024 : u32 access ro

const WDATA_ADDR: u32 = 0x400F8004
const CSR_START: u32 = 1
const CSR_SUM_VLD: u32 = 4
const CSR_BSWAP: u32 = 1 << 12

// The last bytes of a message and its padding: one block, or two when
// fewer than nine bytes of the last one are free.
static var TAIL: [u8; 128] = [0; 128]

// The engine: its DMA channel and its tail buffer.
pub affine struct Sha {
    ch: dma.Channel<15>,
    tail: DmaBuf<u8>,
}

// Claims the engine (SHA256 of the manifest), once per program, with
// DMA15 and the tail buffer, and takes the block out of reset.
#[claim(e)]
pub fn claim(e: dev.Engine) -> Sha {
    RESETS_RESET.sha256 = 0
    while RESETS_RESET_DONE.sha256 == 0 {}
    Sha { ch: dma.channel(DMA15), tail: dma.buffer(&mut TAIL) }
}

// count bytes at addr through the channel into WDATA, the task asleep
// until the channel's interrupt. A transfer a cancelled task left behind
// is stopped first.
async fn feed(addr: u32, count: u32) {
    DMA_CHAN_ABORT = 1 << 15
    while dma_busy<15>() {}
    dma_handoff(addr, count, false)
    dma.arm(15)
    dma_go<15>(addr, WDATA_ADDR, count, dma_ctrl(0, true, false, DREQ_SHA256 as u32, 15))
    loop {
        event.register(&dmairq.DONE[15])   // before the test: the handler may fire at once
        if dma.ended(15) { break }
        await event.pending()
    }
    dma.disarm(15)
    dma_return(addr, count, false)
}

fn word(out: &mut [u8; 32], at: usize, v: u32) {
    out[at & 28] = (v >> 24) as u8
    out[(at & 28) + 1] = (v >> 16) as u8
    out[(at & 28) + 2] = (v >> 8) as u8
    out[(at & 28) + 3] = v as u8
}

// std.crypto.sha256's Sha256 on the engine: the SHA-256 of data.
pub async fn digest(e: &mut Sha, data: &[u8]) -> [u8; 32] {
    SHA256_CSR = CSR_START | CSR_BSWAP   // bytes: DMA_SIZE 0
    let n = data.len()
    let whole = n - n % 64
    if whole != 0 {
        await feed(tr.bytes_addr(data), whole as u32)
    }
    // the tail: what is left, a 1 bit, zeros, the length in bits as 64 bits
    let rest = n - whole
    var i: u32 = 0
    while i < rest as u32 {
        e.tail.set(i, data[whole + i as usize])
        i += 1
    }
    e.tail.set(i, 0x80)
    i += 1
    let total: u32 = if rest < 56 { 64 } else { 128 }
    while i < total - 5 {
        e.tail.set(i, 0)
        i += 1
    }
    let len = n as u32
    e.tail.set(total - 5, (len >> 29) as u8)
    e.tail.set(total - 4, (len >> 21) as u8)
    e.tail.set(total - 3, (len >> 13) as u8)
    e.tail.set(total - 2, (len >> 5) as u8)
    e.tail.set(total - 1, (len << 3) as u8)
    await feed(e.tail.addr(), total)
    while SHA256_CSR as u32 & CSR_SUM_VLD == 0 {}   // the last block's rounds
    var out: [u8; 32] = [0; 32]
    word(&mut out, 0, SHA256_SUM0 as u32)
    word(&mut out, 4, SHA256_SUM1 as u32)
    word(&mut out, 8, SHA256_SUM2 as u32)
    word(&mut out, 12, SHA256_SUM3 as u32)
    word(&mut out, 16, SHA256_SUM4 as u32)
    word(&mut out, 20, SHA256_SUM5 as u32)
    word(&mut out, 24, SHA256_SUM6 as u32)
    word(&mut out, 28, SHA256_SUM7 as u32)
    out
}

// What std.crypto.sha256's hash() resolves to on the RP2350.
#[accel]
pub async fn hash(data: &[u8]) -> [u8; 32] {
    var e = claim(SHA256)
    let d = await digest(&mut e, data)
    e.leak()
    d
}
