// mote: check --target rp2040
// with_timeout abandoning t.done(), which holds the transfer (docs/dma.md
// §8): DMA1 waits for eight bytes, five come, and the timeout cancels the
// wait. The cancel glue closes the transfer it held with Transfer's
// closer, abort(), which stops the channel: the three bytes that come
// after are not moved (cancel.run.sim: 5 transfers), and main sends "T\n".
// The buffer and the channel the glue gets back stay claimed, unused.
use exec.full.with_timeout
use hal.{dma, uart}

static var LINE: [u8; 8] = [0; 8]

async fn main() {
    var rx = uart.rx(GPIO1, baud = 115200)
    var tx = uart.tx(GPIO0, baud = 115200)
    let t = dma.channel(DMA1).start(dma.buffer(&mut LINE), rx.rx_dma())
    match await with_timeout(5.ms(), t.done()) {
        Ok((line, ch)) => {
            await tx.write(79)
            line.leak()
            ch.leak()
        }
        Err(_) => {
            await tx.write(84)
        }
    }
    await tx.write(10)
    rx.leak()
    tx.leak()
}
