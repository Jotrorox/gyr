// WS2812 ("NeoPixel") LED strips (docs/drivers.md §9): one API over the
// concept's `program ws2812`, with the engine the compiler picks from the
// part — PIO on the RP2040 and the RP2350, the cpu engine on the AVR parts
// or wherever mote.toml asks for it with [program.ws2812] engine = "cpu":
//
//     use ws2812
//     var strip = ws2812.driver(pin = GPIO16, count = 16)
//     strip.write(&frame)          // frame: [ws2812.Rgb; 16]
//
// `driver` claims the pin, loads the program onto it and starts it; the
// strip's length is a constant of its type, so a frame of another length
// is a type error at the call. A pixel goes out as the chip wants it: 24
// bits, green, red, blue, each most significant bit first; a 0 is high
// for 375 ns and low for 875, a 1 high for 875 and low for 375, each bit
// 1.25 us. After a frame the line stays low for the latch (LATCH below),
// so each write is shown on its own: `write` returns when the strip shows
// the frame.
//
// A program runs on one state machine, and this one is the driver's, so a
// program has one strip (the compiler refuses a second driver call).

use hal.device.Pin

// The concept's body, verbatim (doc.pdf, "Programmable state machines").
program ws2812 {
    clock 8.mhz()                       // one cycle = 125 ns; one bit = 10 cycles = 1.25 µs
    out data: 1 pin                     // one output pin, driven by the program
    in  tx: u32 shift left 24           // word stream from the CPU, 24 bits used
    loop {                              // every statement costs one cycle, `wait N` costs N
        let b = tx.next()               // 1   line low; stalls low when the FIFO is empty, which is the WS2812 reset
        data = 1                        // 1   high
        wait 2                          // 3   high so far: T0H = 375 ns
        data = b                        // 1   stays high for a 1-bit, falls for a 0-bit
        wait 3                          //     1-bit: high for 7 cycles = 875 ns (T1H)
        data = 0                        // 1
        wait 1                          //     0-bit low 7 cycles = 875 ns (T0L); 1-bit low 3 = 375 ns (T1L)
    }                                   // both bit values take exactly 10 cycles: no branch, nothing to balance
}

// A pixel's colour, 0 to 255 a channel.
pub struct Rgb {
    pub r: u8,
    pub g: u8,
    pub b: u8,
}

// A strip of count pixels, affine as the pin it holds: the running
// program (a handle, nothing at run time: the program's place is the
// compiler's).
pub affine struct Strip<count: usize> {
    prog: Program<ws2812, Running>,
}

// The low time after a frame before the next may start: the latch of the
// WS2812B-V5 and the WS2813 (280 us; the older WS2812 and WS2812B need 50)
// after the words the engine still holds have gone out — at most nine,
// PIO's joined TX FIFO and its output shift register, 30 us each (the cpu
// engine's burst holds none; its isr mode four and one) — with a margin.
const LATCH: Duration = 300.us()
const DRAIN: Duration = 270.us()

// The strip of count pixels on pin, its program loaded there and started:
// `ws2812.driver(pin = GPIO16, count = 16)`. The pin is claimed for good.
#[claim(pin)]
pub fn driver<count: usize>(pin: Pin) -> Strip<count> {
    Strip { prog: ws2812.load(data = pin).start() }
}

// A pixel as the program's word, what write sends: green, red, blue in
// the top 24 bits (the program shifts them out from bit 31).
pub fn grb(p: &Rgb) -> u32 {
    (p.g as u32) << 24 | (p.r as u32) << 16 | (p.b as u32) << 8
}

// Sends a frame and holds the line low for the latch. It waits for room
// in the program's FIFO by spinning, so it runs anywhere: on a core with
// no executor (`core 1 { … }`), in plain code, in a task that may hold the
// core for a frame (16 pixels: 480 us, then the latch).
pub fn write<count: usize>(s: &mut Strip<count>, px: &[Rgb; count]) {
    var i: usize = 0
    while i < count {
        s.prog.tx.push(grb(&px[i])).block()
        i += 1
    }
    latch()
}

// The same from a task: it awaits room in the FIFO, so the core sleeps
// while the program sends (PIO's FIFO interrupt; the cpu engine's burst
// never waits), then holds the line low for the latch.
pub async fn send<count: usize>(s: &mut Strip<count>, px: &[Rgb; count]) {
    var i: usize = 0
    while i < count {
        await s.prog.tx.push(grb(&px[i]))
        i += 1
    }
    latch()
}

// The words in flight out, then the latch: a constant number of cycles of
// the core's clock.
fn latch() {
    (DRAIN + LATCH).spin()
}
