// mote: check --programs
// A computed value to a group of several pins, and a constant (docs/
// program.md §17.3): x's four bits put in place from the group's first
// pin up (the mask's lowest bit, computed at the routine's entry), the
// toggle against what the group holds stored to PINB; 0b0101 a constant
// toggle. Both in one store, so the four pins change together.
program bits {
    clock 1.mhz()
    in word: u8 shift right 8
    out pins: 4 pins
    loop {
        let x = word.next(4)
        pins = x
        wait 3
        pins = 0b0101
        wait 3
    }
}

fn main() -> never {
    let b = bits.load(pins = PB0).start()
    loop {}
}
