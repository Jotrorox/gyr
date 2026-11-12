// mote: check --target rp2040
// A use of the buffer while the DMA holds it (docs/dma.md §1): msg moved
// into the transfer t, so it is not there to touch until t gives it back.
use hal.{dma, uart}

static var MSG: [u8; 6] = b"hello\n"

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let ch = dma.channel(DMA0)
    var msg = dma.buffer(&mut MSG)
    let t = ch.start(msg, tx.tx_dma())
    msg.set(0, 72) // error@+0: 'msg' is used after it moved into 't', which holds it now; it is not there to use until 't' gives it back
    let (msg, ch) = await t.done()
    msg.leak()
    ch.leak()
    tx.leak()
}
