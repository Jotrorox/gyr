// mote: check --target rp2350
// An engine nothing calls claims nothing (docs/accel.md §4): the program
// uses std.math.crc32's update() but never of(), so the DMA sniffer's
// module, loaded for the trait, is not the program's, and DMA11 is free
// for a copy of its own (err_channel.mt calls of()).
use hal.dma
use hal.dma.mem
use std.math.crc32

const MSG: [u8; 9] = "123456789"

static var A: [u32; 4] = [1, 2, 3, 4]
static var B: [u32; 4] = [0; 4]
static var OUT: u32 = 0

async fn main() {
    let c = mem.copy(dma.channel(DMA11), dma.buffer32(&mut A), dma.buffer32(&mut B))
    OUT = crc32.update(0xFFFFFFFF, &MSG) ^ 0xFFFFFFFF
    let (a, b, ch) = await c.done()
    a.leak()
    b.leak()
    ch.leak()
}
