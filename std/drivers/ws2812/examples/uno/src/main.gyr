// The ws2812 driver on an Arduino Uno (the ATmega328P at 16 MHz; build it
// with --target atmega328p): eight LEDs on PB0 (the Uno's D8), a rainbow
// that turns a step every 20 ms. The part has no PIO, so the compiler runs
// the program on the cpu engine, a burst a pixel with interrupts masked
// (docs/program.md §17); the source is the same as on a Pico.
use ws2812
use ws2812.Rgb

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

fn main() -> never {
    var strip = ws2812.driver(pin = PB0, count = 8)
    var px: [Rgb; 8] = [Rgb { r: 0, g: 0, b: 0 }; 8]
    var hue: u8 = 0
    loop {
        var i: usize = 0
        while i < 8 {
            px[i] = wheel(hue +% (i as u8) *% 32)
            i += 1
        }
        strip.write(&px)
        hue +%= 3
        20.ms().spin()
    }
}
