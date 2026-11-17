// mote: check --std ../../../std --target esp32c3 --exec full
// Blink on the full executor of an ESP part (docs/manifest.md §24.6): the
// Arm family's event layer, exec.full's esp start, SYSTIMER as the alarm.
use hal.{gpio, timer}

async fn main() {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
