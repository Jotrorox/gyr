// mote: build --std ../../../std --target esp32c6 -o /dev/null
// A core block on the ESP32-C6 (docs/manifest.md §25, §24.9): the program
// checks, and the RV32 backend refuses the LP core's program by name, at
// the first function of core 1 (its executor's run); the LP core's image
// and how core.lp.start() loads it are task 59's.
use hal.gpio

core lp {
    async fn main() -> never {
        var n: u32 = 0
        loop {
            n +%= 1
        }
    }
}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
    }
}
