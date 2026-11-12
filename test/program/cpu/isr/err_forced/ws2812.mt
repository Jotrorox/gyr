// mote: check
// [program.ws2812] mode = "isr" on a body whose pin events are a few
// cycles apart: isr mode cannot meet its contract, an error at mote.toml
// naming the gap (docs/program.md §17.11).
program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

fn main() -> never {
    let s = ws2812.load(data = PB0).start()
    loop {
        s.tx.push(0x00FF0000).block()
    }
}
