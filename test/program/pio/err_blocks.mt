// mote: check --target rp2040
// Three 20-instruction programs: the first fills 20 of PIO0's 32 slots,
// the second 20 of PIO1's, and the third fits neither; the error says
// what each block holds (docs/program.md §12.4).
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

program c { // error@+0: program 'c' needs 20 instruction slots and a state machine of the PIO engine: PIO0 has 12 of 32 slots free ('a' takes 0..19); PIO1 has 12 of 32 slots free ('b' takes 0..19)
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

fn main() -> never {
    let x = a.load(p = GPIO2).start()
    let y = b.load(p = GPIO3).start()
    let z = c.load(p = GPIO4).start()
    loop {}
}
