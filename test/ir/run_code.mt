// mote: ir --verify --target atmega328p
// The cpu engine's runtime calls its routine through the intrinsic
// run_code (docs/ir.md §4, docs/program.md §17.6): the program's state
// and its Image, the routine's status back. A body without a clock line
// runs a program cycle a core cycle (the ATmega328P's 1 MHz here).
program sampler {
    in clk: 1 pin
    out rx: u8 shift left 8
    loop {
        wait clk == 1
        rx.push(1, 1)
        wait clk == 0
    }
}

fn main() -> never {
    let s = sampler.load(clk = PB0).start()
    loop {
        let _ = s.rx.try_pop()
    }
}
