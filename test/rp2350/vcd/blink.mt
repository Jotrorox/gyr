// mote: check --target rp2350
// A fast blink on the RP2350 for blink.run.sim's VCD: GPIO25 toggled every
// 200 us of counted cycles of the 150 MHz clock.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        timer.delay(200.us())
    }
}
