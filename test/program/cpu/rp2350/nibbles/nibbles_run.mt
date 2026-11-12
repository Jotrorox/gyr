// mote: size
// test/program/pio/nibbles.mt's body on the cpu engine of the rp2350
// (mote.toml), GPIO16..19: each nibble shifted to the group's first pin
// and toggled through GPIO_OUT_XOR (docs/program.md §17.3); compare.sh
// checks its sixteen values against the PIO's.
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
    let h = nibbles.load(bus = GPIO16).start()
    h.tx.push(0x12345678).block()
    h.tx.push(0x9abcdef0).block()
    loop {}
}
