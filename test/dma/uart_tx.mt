// mote: size --target rp2350
// UART over DMA (docs/dma.md, Phase 2 task 37): main hands a static
// buffer holding a message to UART0's transmitter by DMA and awaits the
// transfer. The buffer moves into the transfer and comes back from done();
// meanwhile the DMA moves a byte each time the TX FIFO has room, on its
// own clock, and the core sleeps in WFI until DMA_IRQ_0 wakes main.
// uart_tx.run.sim runs it on the RP2040; test/dma/run.sh checks, over the
// VCD, that the core slept from the first byte until the 47th frame was
// out (79 bytes less the FIFO's 32) and woke on the DMA's interrupt, on
// both parts and both executors.
use hal.{dma, uart}

static var MSG: [u8; 79] = b"Mote moves these bytes by DMA, paced by the TX DREQ of UART0; the core sleeps.\n"

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let ch = dma.channel(DMA0)
    let t = ch.start(dma.buffer(&mut MSG), tx.tx_dma())
    let (msg, ch) = await t.done()
    msg.leak()
    ch.leak()
    tx.leak()
}
