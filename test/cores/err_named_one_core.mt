// mote: check --std ../../std --target esp32c3
// A core block on a part with one core, named as another part names its
// cores (docs/cores.md §1).
use hal.{gpio, timer}

// error@+1: core lp { … } needs a part with more than one core, and the esp32c3 has one (CAPS.cores = 1)
core lp {
    async fn main() -> never {
        loop {
            await timer.after(1.s())
        }
    }
}

async fn main() {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
