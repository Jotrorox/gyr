// mote: ir -v --std ../../std --target attiny85
// doc.pdf's blink after pass inline (docs/passes.md §9): gpio.pin,
// output, mask_of, toggle and timer.delay are copied into main; the Pin,
// Gpio and Output slots become scalars, PB0's fields fold from the flash
// constant, the mask is 1, `PORTB & ~1` and `DDRB | 1` become field_rmw
// (the backend's cbi and sbi), toggle is `PINB = 1`, and the delay's
// duration an immediate (a counted loop); the PB0 constant is dropped.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
