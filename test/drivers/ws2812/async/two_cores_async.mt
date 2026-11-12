// mote: size --target rp2350
// The Phase 2 gate, std/drivers/ws2812/examples/two_cores.mt, with an
// executor on core 1 (docs/drivers.md §9.5, docs/cores.md §2): core 1's
// block is an async fn main that awaits each frame of the shared Spsc
// (asleep until core 0's push rings it) and sends it with the driver's
// `send`, which awaits room in the program's TX FIFO (asleep until the
// PIO block's interrupt, which only core 1's NVIC enables), then logs the
// frame's number on UART1. Core 0 is the example's, unchanged.
// test/drivers/ws2812/run.sh runs it on both parts: the frames decoded,
// the echo, the frame log, core 1 asleep between frames.
use fmt
use hal.{timer, uart, uart1}
use sync.Spsc
use ws2812
use ws2812.Rgb

static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()

core 1 {
    async fn main() -> never {
        var strip = ws2812.driver(pin = GPIO16, count = 16)
        var log = fmt.logger(uart1.tx(GPIO4, baud = 115200))
        var n: u32 = 0
        loop {
            let f = await frames.pop()
            await strip.send(&f)
            log.info("frame {}", n)
            n +%= 1
        }
    }
}

// The colour wheel at position h: red to green to blue and back.
fn wheel(h: u8) -> Rgb {
    if h < 85 {
        Rgb { r: 255 - h * 3, g: h * 3, b: 0 }
    } else if h < 170 {
        let k = h - 85
        Rgb { r: 0, g: 255 - k * 3, b: k * 3 }
    } else {
        let k = h - 170
        Rgb { r: k * 3, g: 0, b: 255 - k * 3 }
    }
}

// n pixels of the wheel from hue on, 16 hue steps apart.
fn rainbow(hue: u8, n: usize) -> [Rgb; 16] {
    var px: [Rgb; 16] = [Rgb { r: 0, g: 0, b: 0 }; 16]
    var i: usize = 0
    while i < n {
        px[i] = wheel(hue +% (i as u8) *% 16)
        i += 1
    }
    px
}

async fn animate() -> never {
    var hue: u8 = 0
    loop {
        _ = frames.try_push(rainbow(hue, 16))
        hue +%= 3
        await timer.after(16.ms())
    }
}

async fn console(var rx: uart.Rx, var tx: uart.Tx<115200>) -> never {
    loop {
        await tx.write(await rx.read())
    }
}

async fn main() {
    let tx = uart.tx(GPIO0, baud = 115200)
    let rx = uart.rx(GPIO1, baud = 115200)
    spawn animate()
    spawn console(rx, tx)
}
