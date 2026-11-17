// mote: check
// A core block on a part that names its cores (docs/cores.md §1): the core fn main runs on.
use hal.{gpio, timer}

// error@+1: core hp runs the program outside every core block (fn main); a core block names another core
core hp {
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
