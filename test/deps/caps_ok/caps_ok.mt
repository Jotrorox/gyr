// mote: check
// "programs | exact-timing" is met by exact-timing on the ATtiny85, and
// the standard library's SHT40 (requires hal.I2cBus) is checked too
// (docs/deps.md §7).
use drivers.strip
use sht40

static var N: u8 = 0

fn main() -> never {
    N = strip.leds()
    loop {}
}
