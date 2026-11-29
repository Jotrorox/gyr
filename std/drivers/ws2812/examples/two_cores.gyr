// doc.pdf, "Tier 2 — RP2350: two tasks, PIO driving WS2812 LEDs on core
// 1", as the Phase 2 gate (docs/drivers.md §9.5, docs/hw.md §14). Core 1
// has no executor (`.block()` is its idiom): it takes each frame of 16
// pixels from the shared Spsc and writes it to the strip on GPIO16 through
// the ws2812 driver (PIO here; the cpu engine elsewhere), then logs the
// frame's number through the deferred logger on UART1 (TX on GPIO4,
// 115200 baud) — so the log holds the frames the strip was sent. Core 0's
// animate task builds a rainbow frame every 16 ms and drops it if core 1
// is behind; its console task echoes UART0 (TX on GPIO0, RX on GPIO1) at
// 115200 baud. The same file builds for the RP2040 (--target rp2040).
use fmt
use hal.{timer, uart, uart1}
use sync.Spsc
use ws2812
use ws2812.Rgb

static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()   // flat values cross cores by memcpy

core 1 {                                                  // no executor on this core: `.block()` is the idiom
    var strip = ws2812.driver(pin = GPIO16, count = 16)   // the compiler picks PIO here; CPU fallback elsewhere
    var log = fmt.logger(uart1.tx(GPIO4, baud = 115200))  // each frame sent, for test/hw/check_ws2812.sh
    var n: u32 = 0
    loop {
        strip.write(&frames.pop().block())
        log.info("frame {}", n)
        n +%= 1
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
        _ = frames.try_push(rainbow(hue, 16))             // built in place in the slot; dropped if core 1 is behind
        hue +%= 3
        await timer.after(16.ms())
    }
}

async fn console(var rx: uart.Rx, var tx: uart.Tx<115200>) -> never {
    loop { await tx.write(await rx.read()) }
}

async fn main() {                                         // set up, spawn, hand over
    let tx = uart.tx(GPIO0, baud = 115200)
    let rx = uart.rx(GPIO1, baud = 115200)
    spawn animate()
    spawn console(rx, tx)
}
