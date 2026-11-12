// mote: check --programs
// The ws2812 driver (docs/drivers.md §9) on the ATmega328P at 16 MHz (an Uno): no PIO, so the cpu engine runs the program, a burst a pixel.
// Two frames of four pixels on PB0; frame.run.sim decodes them with the
// simulator's ws2812 decoder (docs/sim.md §9.10): the pixels, every high
// and low within the WS2812B datasheet's windows, the latch between them.
use ws2812
use ws2812.Rgb

const A: [Rgb; 4] = [Rgb { r: 255, g: 0, b: 0 }, Rgb { r: 0, g: 255, b: 0 }, Rgb { r: 0, g: 0, b: 255 }, Rgb { r: 0x12, g: 0x34, b: 0x56 }]
const B: [Rgb; 4] = [Rgb { r: 1, g: 2, b: 3 }, Rgb { r: 0x80, g: 0x80, b: 0x80 }, Rgb { r: 0, g: 0, b: 0 }, Rgb { r: 255, g: 255, b: 255 }]

fn main() -> never {
    var strip = ws2812.driver(pin = PB0, count = 4)
    strip.write(&A)
    strip.write(&B)
    loop {}
}
