// mote: size --target rp2350
// A computed value written to a group of four pins (docs/program.md §11.1,
// §17.3): the words' nibbles, top first, 5 us each, on GPIO16..19 (`out
// pins, 4 [4]`). cpu/compare.sh runs it beside the cpu engine's runs of
// the same body (cpu/m328p/nibbles_run.mt on PB0..PB3, cpu/rp2040/ and
// cpu/rp2350/nibbles/): the same sixteen values at the same times.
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
