// mote: timing --std ../../../std --target esp32c6
// mote timing on the ESP32-C6 (Phase 3 task 56): the HP core's figures, then
// a line per core of its CORES, the LP core's without a program until task
// 59 compiles one (docs/rv32.md §11). The program is c6_blink.mt's.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
