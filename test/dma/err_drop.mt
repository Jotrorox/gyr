// mote: check --target rp2040
// A transfer dropped (docs/dma.md §1): its buffer would never come back.
use hal.{dma, uart}

static var MSG: [u8; 6] = b"hello\n"

fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    dma.channel(DMA0).start(dma.buffer(&mut MSG), tx.tx_dma()) // error@+0: this drops a value of affine type Transfer<u8, 0>; pass it on, close it or call .leak()
    tx.leak()
}
