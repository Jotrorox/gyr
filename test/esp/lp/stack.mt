// mote: stack --target esp32c6
// mote stack with a loaded core (docs/cores.md §11): core 0's paths and
// lines, then a line per core, the LP core's image against lp_sram with
// its own worst-case stack.
use hal.timer
use sync.Spsc

static q: shared Spsc<u32, 4> in lp_sram = Spsc.new()

core lp {
    var n: u32 = 0
    loop {
        _ = q.try_push(n)
        n +%= 1
        timer.delay(1.ms())
    }
}

fn main() -> never {
    core.lp.start()
    var sum: u32 = 0
    loop {
        if let Some(v) = q.try_pop() { sum +%= v }
    }
}
