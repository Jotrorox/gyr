// mote: check --exec zz=micro --exec hp=full
// --exec NAME=… names a core of the part, and not core 0, whose executor
// --exec full|micro picks (docs/cores.md §2).
use hal.{gpio, timer}

core lp {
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
