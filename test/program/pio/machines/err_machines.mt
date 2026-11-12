// mote: check --target rp2040
// Five programs that mote.toml pins to PIO block 1: a block has four
// state machines, so the fifth is refused, naming the four that run
// there (docs/program.md §12.4).
program a {
    out p: 1 pin
    loop {
        p = 1
        wait 1
        p = 0
    }
}

program b {
    out p: 1 pin
    loop {
        p = 1
        wait 2
        p = 0
    }
}

program c {
    out p: 1 pin
    loop {
        p = 1
        wait 3
        p = 0
    }
}

program d {
    out p: 1 pin
    loop {
        p = 1
        wait 4
        p = 0
    }
}

program e { // error@+0: program 'e' needs 2 instruction slots and a state machine of the PIO engine: PIO1's 4 state machines run 'a', 'b', 'c', 'd'
    out p: 1 pin
    loop {
        p = 1
        wait 5
        p = 0
    }
}

fn main() -> never {
    let pa = a.load(p = GPIO2).start()
    let pb = b.load(p = GPIO3).start()
    let pc = c.load(p = GPIO4).start()
    let pd = d.load(p = GPIO5).start()
    let pe = e.load(p = GPIO6).start()
    loop {}
}
