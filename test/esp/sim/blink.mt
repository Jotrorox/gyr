// mote: size --std ../../../std --target esp32c3
// Blink on the ESP32-C3 SuperMini's LED (GPIO8) on the executor (Phase 3
// task 56): SYSTIMER's comparator 0, routed through the interrupt matrix
// by the startup (docs/rv32.md §4.1), wakes the core from wfi every 500 ms.
// test/hw/esp32c3/mote_blink is the same blink with its log, as a project.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
