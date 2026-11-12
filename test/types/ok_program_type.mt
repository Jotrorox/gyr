// mote: check
// A program's handle named as a type (docs/program.md §4): Program<P,
// Running> as a struct's field and Program<P, Loaded> as a function's
// result, so a driver keeps the handle it made (docs/drivers.md §9).
use hal.device.Pin

program blink {
    clock 1.mhz()
    out led: 1 pin
    in on: u8
    loop {
        led = on.next(1)
        wait 3
    }
}

const LED: Pin = Pin { port: 0, bit: 2 }

struct Lamp {
    prog: Program<blink, Running>,
}

fn loaded() -> Program<blink, Loaded> {
    blink.load(led = LED)
}

fn on(l: &Lamp) {
    l.prog.on.push(1).block()
}

fn main() -> never {
    let l = Lamp { prog: loaded().start() }
    on(&l)
    loop {}
}
