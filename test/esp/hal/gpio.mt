// mote: check --std ../../../std --target esp32c3
// hal.gpio on the ESP32-C3 (docs/manifest.md §24.6): the SuperMini's LED on
// GPIO8 and its BOOT button on GPIO9, pulled up, through the GPIO matrix;
// a busy-wait delay between the toggles.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    let button = gpio.input(gpio.pin(GPIO9), pullup)
    loop {
        if button.is_low() { led.set_high() } else { led.toggle() }
        timer.delay(500.ms())
    }
}
