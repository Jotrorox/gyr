// mote: size -v --target attiny85 --programmer micronucleus
// An image for micronucleus 1.x keeps vectors 0 to 2 although the program
// binds none: the bootloader moves the rjmps of words 0 and 2 below itself
// (docs/avr.md §4, docs/hw.md §2), and -v says why the table ends there.
use hal.gpio

fn main() -> never {
    let led = gpio.pin(PB1).output()
    led.set_high()
    loop {}
}
