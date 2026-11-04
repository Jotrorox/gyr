// mote: check --target atmega328p
// A synchronous program on the ATmega328P: hal.gpio and hal.timer are
// written for any part whose manifest names its pins, ports and GPIORs
// (docs/exec.md §7); the executor's modules are not loaded for it, and
// the manifest gives the names hal.gpio's edge() defaults to (`change`).
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(PB5).output()
    let btn = gpio.pin(PB0).input(pullup)
    loop {
        if btn.is_low() { led.toggle() }
        timer.delay(100.ms())
    }
}
