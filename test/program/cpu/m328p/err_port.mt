// mote: check
// A pin group is its first pin and the ones after it in the same port
// (docs/program.md §14.1): on AVR the cpu engine drives a group through
// its port's PINx, so a group may not run out of its port.
program bus {
    out d: 3 pins
    in tx: u8
    loop {
        let b = tx.next(8)
        d = 5
        wait 4
        d = 2
        wait 20
    }
}

fn main() -> never {
    let h = bus.load(d = PB6).start() // error@+0: pin group 'd' of program 'bus' takes 3 pins from PB6, bits 6 to 8 of its port, and bit 8 is no pin of the atmega328p (its manifest's pins are PB0 to PD7)
    loop {}
}
