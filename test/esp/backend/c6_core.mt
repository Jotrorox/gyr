// mote: size --std ../../../std --target esp32c6
// A core block on the ESP32-C6 (docs/manifest.md §25, §24.9): since task
// 59 the LP core's program is an image of its own in lp_sram (docs/cores.md
// §11), built and shown on its own line; nothing calls core.lp.start(), so
// it is never started, which the build warns about.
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
