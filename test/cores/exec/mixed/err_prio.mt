// mote: check
// A task of a priority executor spawned by the program on the micro
// executor, beside a core on the full one: the micro executor has one
// level.
use hal.{gpio, timer}

#[executor(priority = high)]
async fn control(out: gpio.Output) -> never {
    var o = out
    loop {
        await timer.after(1.ms())
        o.toggle()
    }
}

core 1 {
    async fn main() -> never {
        // error@+1: core 1's program runs the micro executor, which has one level, and spawns control, a task of #[executor(priority = high)]: give the core the full executor ([core.N] exec = "full") or spawn the task from a program that runs it (docs/cores.md §2)
        spawn control(gpio.pin(GPIO2).output())
        loop {
            await timer.after(1.ms())
        }
    }
}

async fn main() -> never {
    loop {
        await timer.after(1.ms())
    }
}
