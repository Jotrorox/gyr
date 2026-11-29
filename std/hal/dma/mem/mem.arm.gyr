// A memory-to-memory copy by DMA (docs/dma.md §2): two claimed buffers of
// one element type, the first copied into the second, unpaced (TREQ 0x3F:
// an element a clk_sys cycle), both held by the copy until done() gives
// them back with the channel. Its own module because a module has one
// done(): hal.dma's is the peripheral transfer's.
//
//     let c = mem.copy(ch, src, dst)
//     let (src, dst, ch) = await c.done()

use exec.event
use hal.dma
use hal.dma.Channel
use hal.dma.irq as dmairq
use hal.traits.DmaBuf

pub const REQUIRES: Str = "dma"

// A running copy, the counterpart of hal.dma's Transfer.
pub affine struct Copy<T, n: u8> {
    ch: Channel<n>,
    src: DmaBuf<T>,
    dst: DmaBuf<T>,
    count: u32,
}

// Starts copying the elements of src into dst (as many as the shorter
// has); the manifest's dma_handoff sees both first.
pub fn copy<T, n: u8>(c: Channel<n>, src: DmaBuf<T>, dst: DmaBuf<T>) -> Copy<T, n> {
    let count = if src.len() < dst.len() { src.len() } else { dst.len() }
    let bytes = count *% src.size() as u32
    dma_handoff(src.addr(), bytes, false)
    dma_handoff(dst.addr(), bytes, true)
    dma.arm(n)
    let size: u32 = if src.size() == 4 { 2 } else if src.size() == 2 { 1 } else { 0 }
    dma_go<n>(src.addr(), dst.addr(), count, dma_ctrl(size, true, true, 0x3F, n as u32))
    Copy { ch: c, src: src, dst: dst, count: count }
}

// Waits for the copy and gives both buffers and the channel back.
pub async fn done<T, n: u8>(c: Copy<T, n>) -> (DmaBuf<T>, DmaBuf<T>, Channel<n>) {
    loop {
        event.register(&dmairq.DONE[n])
        if dma.ended(n) { break }
        await event.pending()
    }
    let Copy { ch, src, dst, count } = c
    dma.disarm(n)
    let bytes = count *% src.size() as u32
    dma_return(src.addr(), bytes, false)
    dma_return(dst.addr(), bytes, true)
    (src, dst, ch)
}
