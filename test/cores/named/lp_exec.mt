// mote: check --cores --exec lp=micro
// --exec NAME=… on a part that names its cores (docs/cores.md §2): it
// comes before mote.toml's [core.lp], so the LP core runs the micro
// executor.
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
