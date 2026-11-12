// mote: check --target rp2040
// How the PIO engine drives pin groups (docs/program.md §11.1): computed
// values (a variable, a stream's bits) go to one group, through OUT and
// MOV PINS; constants to at most two more, by SET (up to 5 pins) and
// side-set (up to 4).
program three {
    out a: 1 pin
    out b: 1 pin
    out c: 1 pin
    loop {
        a = 1
        b = 1
        c = 1 // error@+0: program 'three' writes constants to three pin groups, 'a', 'b' and 'c': the PIO engine writes them with SET and side-set, one group each
    }
}

program two {
    out a: 1 pin
    out b: 1 pin
    in tx: u8
    loop {
        a = tx.next()
        b = tx.next() // error@+0: program 'two' writes computed values to two pin groups, 'a' and 'b': the PIO engine writes them to one group (OUT and MOV PINS)
    }
}

program wide {
    out bus: 8 pins
    loop {
        bus = 3 // error@+0: program 'wide' writes constants to 'bus', which has 8 pins: the PIO engine's SET drives at most 5
    }
}

program streams {
    out p: 1 pin
    in a: u8
    in b: u8 // error@+0: program 'streams' has two in streams, 'a' and 'b': the PIO engine has one FIFO from the CPU to a state machine
    loop { p = a.next(); p = b.next() }
}
