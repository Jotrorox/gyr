// Blink as doc.pdf writes it ("Syntax in one glance"); bench/c/blink.c is
// the same in C, and test/avr/blink runs it.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
