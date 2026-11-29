// A debounce loop: a button on PB2 (pulled up, active low) toggles the
// LED on PB0 once per press, after it has stayed low for 20 ms.
// bench/c/debounce.c is the same in C.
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
