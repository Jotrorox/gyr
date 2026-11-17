// mote: check
// A core block on a part that names its cores (docs/cores.md §1): a name that is no core's.
use hal.{gpio, timer}

// error@+1: core xx: the esp32c6's cores are named, hp and lp (its manifest's CORES)
core xx {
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
