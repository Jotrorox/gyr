// mote: check
// A strip's length is a constant of its type (docs/drivers.md §9.1): a
// frame of another length is a type error at the call, not a trap.
use ws2812
use ws2812.Rgb

fn main() -> never {
    var strip = ws2812.driver(pin = GPIO16, count = 4)
    let three: [Rgb; 3] = [Rgb { r: 1, g: 2, b: 3 }; 3]
    strip.write(&three) // error@+0: expected &[Rgb; 4], found &ram [Rgb; 3]
    loop {}
}
