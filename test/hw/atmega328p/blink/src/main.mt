// mote: size
// Blink as doc.pdf writes it, on the Uno's LED (PB5, D13) at its 16 MHz:
// on for 500 ms, off for 500 ms, behind optiboot (mote.toml). The source
// is test/hw/attiny85/blink's but for the pin. blink.run.sim times it.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
