// mote: check --std ../../../../std
// The ws2812 driver on an ATtiny85 at 8 MHz (docs/drivers.md §9.2): the
// part has no PIO, and the cpu engine cannot meet the body's `wait 2`
// (three program cycles of 125 ns are three core cycles here, and its
// code between the two pin writes takes five). The error is at the
// driver's wait, the engine's (docs/program.md §17.3); a note points at
// this program's call of the driver, which loads it.
use ws2812

fn main() -> never {
    var strip = ws2812.driver(pin = PB0, count = 8)
    loop {}
}
