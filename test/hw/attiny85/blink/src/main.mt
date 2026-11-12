// mote: flash --dry-run
// Blink as doc.pdf writes it, on the Digispark's LED (PB1), at the board's
// 16.5 MHz: on for 500 ms, off for 500 ms. This case is what `mote flash
// test/hw/attiny85/blink` would do, without the board: the image and its
// bar (at most 120 bytes, the Phase 1 gate), the checks micronucleus needs,
// and the avrdude command line. blink.run.sim measures the period.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB1).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
