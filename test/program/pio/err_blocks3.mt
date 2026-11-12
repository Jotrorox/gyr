// mote: check --target rp2350
// The RP2350's three PIO blocks (docs/program.md §12.4, §14.5): three
// 20-instruction programs take 20 of the 32 slots of PIO0, PIO1 and PIO2,
// and a fourth fits none; the error says what each block holds.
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

program b {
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

program c {
    out p: 1 pin
    loop {
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
    }
}

program d { // error@+0: program 'd' needs 20 instruction slots and a state machine of the PIO engine: PIO0 has 12 of 32 slots free ('a' takes 0..19); PIO1 has 12 of 32 slots free ('b' takes 0..19); PIO2 has 12 of 32 slots free ('c' takes 0..19)
    out p: 1 pin
    loop {
        p = 0
        p = 0
        p = 1
        p = 1
        p = 0
        p = 0
        p = 1
        p = 1
        p = 0
        p = 0
        p = 1
        p = 1
        p = 0
        p = 0
        p = 1
        p = 1
        p = 0
        p = 0
        p = 1
        p = 1
    }
}

fn main() -> never {
    let x = a.load(p = GPIO2).start()
    let y = b.load(p = GPIO3).start()
    let z = c.load(p = GPIO4).start()
    let w = d.load(p = GPIO5).start()
    loop {}
}
