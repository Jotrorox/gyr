// mote: check --std ../../std --target attiny85
// doc.pdf's example of a second claim, with its wording: the error names
// the binding that holds the pin, and notes where it was claimed
// (docs/manifest.md §7). A claim that initialises no binding is named by
// its pin alone.
use hal.gpio

fn main() -> never {
    let led = gpio.pin(PB0).output()      // PB0 is now an Output
    let btn = gpio.pin(PB2).input(pullup)
    // error@+1: PB0 already claimed by `led`
    let sda = gpio.pin(PB0)
    gpio.pin(PB3).output().set(true)
    // error@+1: PB3 already claimed
    let spare = gpio.pin(PB3)
    loop {}
}
