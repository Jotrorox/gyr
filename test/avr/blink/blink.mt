// mote: build --target attiny85 --asm
// Blink, as doc.pdf writes it ("Syntax in one glance"): the HAL's
// gpio.pin claims PB0 (the device prelude names it), output() makes it an
// output, toggle() writes PINB, and timer.delay(BLINK) is a counted loop
// whose count comes from the clock at compile time (docs/avr.md §6.8).
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
