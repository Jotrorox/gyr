// mote: check --target rp2040
// A transfer abandoned by with_timeout (docs/dma.md §4): DMA1 waits for
// eight bytes, five come. with_timeout gives up on t.wait(), which only
// borrows the transfer, so main still holds it and abort() stops the
// channel and gives the buffer back with the five bytes it moved; main
// sends those, then "|5\n". (Abandoning t.done() instead, which holds the
// transfer, aborts it in the cancel glue and loses the buffer: cancel.mt.)
use exec.full.with_timeout
use hal.{dma, uart}

static var LINE: [u8; 8] = [0; 8]

async fn main() {
    var rx = uart.rx(GPIO1, baud = 115200)
    var tx = uart.tx(GPIO0, baud = 115200)
    var t = dma.channel(DMA1).start(dma.buffer(&mut LINE), rx.rx_dma())
    let n: u8 = match await with_timeout(5.ms(), t.wait()) {
        Ok(_) => 8,
        Err(_) => 0,
    }
    let (line, ch, moved) = t.abort()
    var i: u32 = 0
    while i < moved {
        await tx.write(line.get(i))
        i += 1
    }
    await tx.write(124)
    await tx.write(48 + moved as u8 + n)
    await tx.write(10)
    line.leak()
    ch.leak()
    rx.leak()
    tx.leak()
}
