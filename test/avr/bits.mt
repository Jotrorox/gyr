// mote: build --target attiny85 --asm
// Bit tests (docs/avr.md §6.1): bench/debounce.mt's loop. Each
// `btn.is_low()` is inlined (docs/passes.md §9) into `PINB & 4 == 0` and
// becomes `sbic`/`sbis PINB, 2` and an `rjmp`; the configuration is four
// sbi/cbi. bits.run.sim presses the button and shows the LED toggling
// once per press, after the 20 ms debounce.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(PB0).output()
    let btn = gpio.pin(PB2).input(pullup)
    loop {
        if btn.is_low() {
            timer.delay(20.ms())
            if btn.is_low() {
                led.toggle()
                while btn.is_low() {}
            }
        }
    }
}
