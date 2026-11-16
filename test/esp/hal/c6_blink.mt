// mote: check --std ../../../std --target esp32c6 --exec full
// The same blink on the ESP32-C6's HP core (docs/manifest.md §24.6): its
// GPIO, IO MUX and SYSTIMER registers have the C3's names.
use hal.{gpio, timer}

async fn main() {
    let led = gpio.output(gpio.pin(GPIO15))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
