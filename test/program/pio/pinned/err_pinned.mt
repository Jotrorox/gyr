// mote: check --target rp2040
// Two 20-instruction programs that mote.toml pins to PIO block 0
// ([program.a] block = 0, [program.b] block = 0): 40 slots on a block of
// 32, so the second is refused with the slot count, both programs named
// (docs/program.md §12.4).
program a {
    out p: 1 pin
    loop {
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
    }
}

program b { // error@+0: program 'b' needs 20 instruction slots and a state machine of the PIO engine: PIO0 has 12 of 32 slots free ('a' takes 0..19)
    out p: 1 pin
    loop {
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
    }
}

fn main() -> never {
    let x = a.load(p = GPIO2).start()
    let y = b.load(p = GPIO3).start()
    loop {}
}
