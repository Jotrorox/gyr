// mote: check --programs
// uart_tx.mt with [program.uart_tx] mode = "burst" in mote.toml: a burst,
// with interrupts masked for a whole frame, although isr mode could run it
// (docs/program.md §17.11).
program uart_tx {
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
    let tx = uart_tx.load(line = PB1).start()
    loop {
        tx.data.push(0x55 << 1).block()
    }
}
