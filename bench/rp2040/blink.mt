// bench/blink.mt on the RP2040 (bench/size.sh's Cortex-M column): the
// Pico's LED on GPIO25 toggled every 500 ms, as bench/c/rp2040/blink.c.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
