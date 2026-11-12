// mote: check
// A program's handle (docs/program.md §4), as doc.pdf's example uses it:
// load() takes the pin groups by name and gives Program<P, Loaded>,
// start() Program<P, Running>; a stream is a Fifo of its word type.
use hal.device.Pin

program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

const GP16: Pin = Pin { port: 0, bit: 16 }

async fn main() {
    var strip = ws2812.load(data = GP16).start()
    loop { await strip.tx.push(0x00FF00 << 8) }
}
