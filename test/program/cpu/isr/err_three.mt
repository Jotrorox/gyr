// mote: check
// Three programs on the cpu engine of the ATmega328P: two run (each in isr
// mode on a compare of Timer1 of its own, or as a burst), the third is
// refused naming them (docs/program.md §17.2, §17.11).
program a {
    clock 76_800.hz()
    out line: 1 pin
    in data: u16 shift right 9
    line = 1
    loop {
        line = data.next()
        wait 6
        loop 8 {
            line = data.next()
            wait 6
        }
        line = 1
        wait 7
    }
}

program b {
    clock 76_800.hz()
    out line: 1 pin
    in data: u16 shift right 9
    line = 1
    loop {
        line = data.next()
        wait 6
        loop 8 {
            line = data.next()
            wait 6
        }
        line = 1
        wait 7
    }
}

// error@+1: program 'c' needs a state slot of the cpu engine, which runs 2 programs on this part, each in isr mode on a compare of its own: 'a' (isr mode, compare 0), 'b' (isr mode, compare 1)
program c {
    clock 76_800.hz()
    out line: 1 pin
    in data: u16 shift right 9
    line = 1
    loop {
        line = data.next()
        wait 6
        loop 8 {
            line = data.next()
            wait 6
        }
        line = 1
        wait 7
    }
}

fn main() -> never {
    let x = a.load(line = PB1).start()
    let y = b.load(line = PB2).start()
    let z = c.load(line = PB3).start()
    loop {}
}
