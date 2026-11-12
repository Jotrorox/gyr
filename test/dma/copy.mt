// mote: check --target rp2040
// A memory-to-memory copy by DMA (hal.dma.mem, docs/dma.md §2): DMA2
// copies the eight words of one claimed static into another, unpaced, and
// gives both back with the channel; main sends the copy's checksum, the
// sum of (k + 1) × word k over k < 8, which is 204 (0xcc) for words 1..8.
use hal.{dma, uart}
use hal.dma.mem

static var A: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var B: [u32; 8] = [0; 8]

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let c = mem.copy(dma.channel(DMA2), dma.buffer32(&mut A), dma.buffer32(&mut B))
    let (a, b, ch) = await c.done()
    var s: u32 = 0
    var i: u32 = 0
    while i < 8 {
        s += b.get(i) * (i + 1)
        i += 1
    }
    await tx.write(s as u8)
    a.leak()
    b.leak()
    ch.leak()
    tx.leak()
}
