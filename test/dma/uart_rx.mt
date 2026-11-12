// mote: check --target rp2040
// UART receive by DMA (docs/dma.md §2): DMA1 fills an 8-byte buffer from
// UART0's RX FIFO, paced by its RX DREQ, as bytes arrive; main sleeps
// until the eighth, then sends the buffer back out by DMA0 on the
// transmitter. uart_rx.run.sim feeds it from the script's UART.
use hal.{dma, uart}

static var LINE: [u8; 8] = [0; 8]

async fn main() {
    var rx = uart.rx(GPIO1, baud = 115200)
    var tx = uart.tx(GPIO0, baud = 115200)
    let rx_ch = dma.channel(DMA1)
    let t = rx_ch.start(dma.buffer(&mut LINE), rx.rx_dma())
    let (line, rx_ch) = await t.done()
    let tx_ch = dma.channel(DMA0)
    let (line, tx_ch) = await tx_ch.start(line, tx.tx_dma()).done()
    line.leak()
    rx_ch.leak()
    tx_ch.leak()
    rx.leak()
    tx.leak()
}
