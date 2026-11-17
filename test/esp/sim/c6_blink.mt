// mote: size --std ../../../std --target esp32c6
// Blink on the ESP32-C6's HP core (Phase 3 task 56): GPIO8 on the full
// executor, the C6's default for the HP core (its CORES section); the
// startup routes SYSTIMER_TARGET0 through INTMTX's map and PLIC MX's
// line controls (docs/manifest.md §24.3, docs/rv32.md §4.1).
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
