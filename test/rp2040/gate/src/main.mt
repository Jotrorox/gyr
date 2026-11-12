// mote: size
// The Phase 2 gate's first rehearsal (test/rp2040/gate.sh): a WS2812
// strip on GPIO16 driven by the PIO engine's lowering of the concept's
// body, fed by async fn main on the micro executor, which sleeps in WFI
// while the FIFO is full; each frame's colours are built in a growing
// array on the data stack ([memory] data in mote.toml) and each frame is
// logged through std.fmt on UART0's TX (GPIO0) at 115200 baud.
use fmt
use hal.{timer, uart}

program ws2812 {
    clock 8.mhz()                       // one cycle = 125 ns; one bit = 10 cycles = 1.25 µs
    out data: 1 pin                     // the strip's data line
    in  tx: u32 shift left 24           // GRB words from the CPU, 24 bits used
    loop {
        let b = tx.next()               // stalls low when the FIFO is empty: the WS2812 reset
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

// Frame n of a chase along the strip: n % 16 + 1 pixels lit, the head
// brightest, as GRB words in the top 24 bits. The array is the caller's,
// on the data stack (main bounds it, max = 16): from 10 pixels on the
// joined TX FIFO and the OSR are full, and main's push waits.
fn frame(n: u16) -> [u32; >..] {
    var px: [u32; >..] = []
    let lit = (n % 16 + 1) as u32
    var i: u32 = 0
    while i < lit {
        let level = (i + 1) * 255 / lit
        px.push((level << 16 | (255 - level) << 8) << 8)
        i += 1
    }
    px
}

async fn main() -> never {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    let strip = ws2812.load(data = GPIO16).start()
    log.info("gate: ws2812 on GPIO16, log on GPIO0")
    var n: u16 = 0
    loop {
        let px: [u32; >..] = frame(n) max = 16
        var i: usize = 0
        while i < px.len() {
            await strip.tx.push(px[i])
            i += 1
        }
        log.info("frame {}: {} pixels", n, px.len() as u8)
        n +%= 1
        await timer.after(2.ms())
    }
}
