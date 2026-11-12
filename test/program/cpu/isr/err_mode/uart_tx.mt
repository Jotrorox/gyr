// mote: check
// mote.toml's [program.uart_tx] mode = "fast": an error at mote.toml, which
// names the two modes (docs/program.md §17.11).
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
