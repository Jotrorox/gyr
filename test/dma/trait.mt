// mote: check --target rp2350
// hal.traits' Dma (docs/dma.md §4): a driver written against the trait,
// given hal.dma's Channel. send() hands the buffer over and gives it back
// when every byte has gone; the driver then writes its first byte again,
// and trait.run.sim reads "Mote\nM" on GPIO0.
use hal.{dma, uart}
use hal.traits.{Dma, DmaBuf, DmaTarget}

static var TEXT: [u8; 5] = b"Mote\n"

async fn say<D: Dma>(d: &mut D, buf: DmaBuf<u8>, to: DmaTarget) -> DmaBuf<u8> {
    await d.send(buf, to)
}

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    var ch = dma.channel(DMA4)
    let text = await say(&mut ch, dma.buffer(&mut TEXT), tx.tx_dma())
    await tx.write(text.get(0))
    text.leak()
    ch.leak()
    tx.leak()
}
