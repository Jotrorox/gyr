// mote: check --target rp2350
// The engine owns its DMA channel (docs/accel.md §4.1): crc32.of resolves
// to the DMA sniffer, whose module claims DMA11, and the program takes
// DMA11 for a copy of its own. On the ATmega328P, or with [accel] crc32 =
// "software", the same program is accepted.
use hal.dma
use hal.dma.mem
use std.math.crc32

const MSG: [u8; 9] = "123456789"

static var A: [u32; 4] = [1, 2, 3, 4]
static var B: [u32; 4] = [0; 4]
static var OUT: u32 = 0

async fn main() {
    // error@+1: DMA11 is claimed by hal.accel.rp2_sniffer, the engine an accelerated trait the program uses resolved to (mote size --accel; docs/accel.md §4)
    let c = mem.copy(dma.channel(DMA11), dma.buffer32(&mut A), dma.buffer32(&mut B))
    OUT = await crc32.of(&MSG)
    let (a, b, ch) = await c.done()
    a.leak()
    b.leak()
    ch.leak()
}
