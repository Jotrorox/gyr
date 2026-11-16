// mote: check
// A core block on a part that names its cores (docs/cores.md §1): a number on a part that names its cores.
use hal.{gpio, timer}

// error@+1: core 1: the esp32c6's cores are named, hp and lp (its manifest's CORES)
core 1 {
    async fn main() -> never {
        var n: u32 = 0
        loop {
            n +%= 1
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
