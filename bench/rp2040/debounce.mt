// bench/debounce.mt on the RP2040: a button on GPIO2 (pulled up) toggles
// the LED on GPIO25, debounced by 20 ms, as bench/c/rp2040/debounce.c.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    let btn = gpio.pin(GPIO2).input(pullup)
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
