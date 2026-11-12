// mote: size
// test/hw/attiny85/blink on the RP2040 (docs/exec.md §13): hal.gpio and
// hal.timer's delay, the Pico's LED on GPIO25 toggled every 500 ms of
// counted cycles of the configured 125 MHz clock.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        timer.delay(500.ms())
    }
}
