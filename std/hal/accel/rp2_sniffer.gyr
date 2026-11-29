// hal.accel.rp2_sniffer: the DMA's sniffer on the RP2040 and the RP2350 as
// the engine of std.math.crc32 (docs/accel.md §4.3). The sniffer
// (RP2040 datasheet §2.5.5.2, RP2350 datasheet §12.6.8; SNIFF_CTRL and
// SNIFF_DATA as the pico-sdk's hardware/regs/dma.h gives them) watches the
// data one channel reads and runs it through a checksum: here CRC-32 over
// bit-reversed data (CALC 1) from 0xFFFFFFFF, read back bit-reversed and
// inverted (OUT_REV, OUT_INV), which is CRC-32 as zip has it. The channel
// reads the message where it lies, a byte a transfer, unpaced, into one
// word of the engine's that nothing reads; the task sleeps until the
// channel's interrupt.
//
// The engine owns the sniffer and its channel, DMA11 (the last channel
// both parts have), and the sink: claim() claims SNIFFER and DMA11, each
// once per program, so a program that also takes DMA11, or the sniffer,
// for itself is refused as two claims of a pin are.

use exec.event
use hal.device as dev
use hal.dma
use hal.dma.irq as dmairq
use hal.traits as tr
use hal.traits.DmaBuf

// SNIFF_CTRL: EN (0), DMACH (4:1), CALC (8:5; 1: CRC-32 over bit-reversed
// data), OUT_REV (10), OUT_INV (11).
const SNIFF_CRC32: u32 = 1 | 11 << 1 | 1 << 5 | 1 << 10 | 1 << 11

// What the channel writes: each byte of the message, over the last.
static var SINK: [u32; 1] = [0]

// The engine: its channel and the sink.
pub affine struct Sniffer {
    ch: dma.Channel<11>,
    sink: DmaBuf<u32>,
}

// Claims the engine (SNIFFER of the manifest), once per program, with
// DMA11 and the sink.
#[claim(e)]
pub fn claim(e: dev.Engine) -> Sniffer {
    Sniffer { ch: dma.channel(DMA11), sink: dma.buffer32(&mut SINK) }
}

// The CRC-32 of data through the sniffer: what std.math.crc32's of()
// resolves to on a part whose manifest lists this engine.
pub async fn checksum(e: &mut Sniffer, data: &[u8]) -> u32 {
    let n = data.len() as u32
    if n == 0 { return 0 }   // a transfer of no bytes is not a transfer
    let at = tr.bytes_addr(data)
    DMA_CHAN_ABORT = 1 << 11   // a transfer a cancelled task left behind
    while dma_busy<11>() {}
    DMA_SNIFF_DATA = 0xFFFFFFFF
    DMA_SNIFF_CTRL = SNIFF_CRC32
    dma_handoff(at, n, false)
    dma.arm(11)
    dma_go<11>(at, e.sink.addr(), n, dma_ctrl(0, true, false, 0x3F, 11) | DMA_SNIFF_EN)
    loop {
        event.register(&dmairq.DONE[11])   // before the test: the handler may fire at once
        if dma.ended(11) { break }
        await event.pending()
    }
    dma.disarm(11)
    dma_return(at, n, false)
    let crc = DMA_SNIFF_DATA as u32
    DMA_SNIFF_CTRL = 0
    crc
}

// What std.math.crc32's of() resolves to.
#[accel]
pub async fn of(data: &[u8]) -> u32 {
    var e = claim(SNIFFER)
    let c = await checksum(&mut e, data)
    e.leak()
    c
}
