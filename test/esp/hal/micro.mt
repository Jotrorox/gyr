// mote: check --std ../../../std --target esp32c3 --exec micro
// Blink on the micro executor of an ESP part (docs/manifest.md §24.6):
// exec.micro's esp file, hal.timer.tick on SYSTIMER's comparator 0.
use hal.{gpio, timer}

async fn main() {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
