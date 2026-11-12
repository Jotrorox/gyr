// mote: check
// A handle named in a function's signature that only passes it on
// (docs/program.md §4): Program<P, Loaded> in and Program<P, Running> out.
use hal.device.Pin

program tick {
    out led: 1 pin
    loop {
        led = 1
        wait 4
        led = 0
        wait 4
    }
}

const LED: Pin = Pin { port: 0, bit: 3 }

fn run(p: Program<tick, Loaded>) -> Program<tick, Running> {
    p.start()
}

fn main() -> never {
    let r = run(tick.load(led = LED))
    r.restart()
    loop {}
}
