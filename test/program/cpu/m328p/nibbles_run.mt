// mote: size
// test/program/pio/nibbles.mt's body on the cpu engine, PB0..PB3: each
// nibble put in place pin by pin from the mask's lowest bit and toggled
// through PINB (docs/program.md §17.3); compare.sh checks its sixteen
// values against the PIO's.
program nibbles {
    clock 1.mhz()
    out bus: 4 pins                     // a computed value to four pins
    in tx: u32 shift left 32
    loop {
        bus = tx.next(4)                // the word's top nibble first
        wait 4                          // 5 us a nibble
    }
}

fn main() -> never {
    let h = nibbles.load(bus = PB0).start()
    h.tx.push(0x12345678).block()
    h.tx.push(0x9abcdef0).block()
    loop {}
}
