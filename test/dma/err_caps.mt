// mote: check --target atmega328p
// hal.dma on a part without DMA (docs/dma.md §7): refused at the use,
// naming the capability, before anything is resolved.
use hal.dma // error@+0: hal.dma cannot be used on the atmega328p: it needs dma, and the atmega328p does not have dma (its CAPS, docs/manifest.md §17)

static var BUF: [u8; 4] = [0; 4]

fn main() {
    let b = dma.buffer(&mut BUF)
    b.leak()
}
