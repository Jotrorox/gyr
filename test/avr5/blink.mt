// mote: build --asm
// Blink on big5 (an avr5 part, hal/devices/big5) at 16 MHz: no vector is
// bound, so there is no table and the startup is at 0 (docs/avr.md §4);
// PB5 toggles every 500 ms of counted loop. blink.run.sim times it.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        timer.delay(500.ms())
    }
}
