// mote: check --cores
// The ESP32-C6's cores by name (docs/cores.md §7): the HP core runs fn
// main and its tasks, the LP core its block's, each with what its CORES
// section gives it (clock, RAM region, tier, how it starts) and the
// executor mote.toml's [core.lp] picks, the full one. The LP core does
// not wait for time: its timer is LP_TIMER (task 59), and SYSTIMER's
// handler in both programs is refused at link (docs/cores.md §2).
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
