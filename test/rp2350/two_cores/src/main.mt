// mote: size
// doc.pdf, "Tier 2 — RP2350: two tasks, PIO driving WS2812 LEDs on core
// 1" (docs/cores.md §10): core 1 runs no executor, `.block()` is its
// idiom; it takes each frame of 16 pixels from the shared Spsc (a ring of
// two frames in SRAM: an element of 48 bytes) and pushes it into the
// ws2812 program's TX FIFO, GRB in the top 24 bits. Core 0's animate task
// builds a rainbow frame every 16 ms and drops it if core 1 is behind;
// its console task echoes UART0 (RX on GPIO1, TX on GPIO0) at 115200
// baud. The ws2812 program is the gate rehearsal's (test/rp2040/gate)
// until task 42's driver.
use hal.{timer, uart}
use sync.Spsc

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

struct Rgb {
    r: u8,
    g: u8,
    b: u8,
}

static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()   // flat values cross cores by copy

core 1 {                                                  // no executor on this core: `.block()` is the idiom
    let strip = ws2812.load(data = GPIO16).start()        // PIO here (task 42's driver picks the engine)
    loop {
        let f = frames.pop().block()
        var i: usize = 0
        while i < 16 {
            let p = f[i]
            strip.tx.push(((p.g as u32) << 16 | (p.r as u32) << 8 | p.b as u32) << 8).block()
            i += 1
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
        _ = frames.try_push(rainbow(hue, 16))             // dropped if core 1 is behind
        hue +%= 3
        await timer.after(16.ms())
    }
}

async fn console(var rx: uart.Rx, var tx: uart.Tx<115200>) -> never {
    loop {
        await tx.write(await rx.read())
    }
}

async fn main() {                                         // set up, spawn, hand over
    let tx = uart.tx(GPIO0, baud = 115200)
    let rx = uart.rx(GPIO1, baud = 115200)
    spawn animate()
    spawn console(rx, tx)
}
