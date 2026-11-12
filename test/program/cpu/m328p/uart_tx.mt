// mote: check --programs
// test/program/uart_tx.mt's body on the cpu engine at 16 MHz: 17.36 core cycles
// a program cycle at 921.6 kHz, each event within half a cycle of its
// rounding (docs/program.md §17.3), the counted loop's passes 139 cycles.
program uart_tx {
    clock 921_600.hz()
    out line: 1 pin
    in data: u8 shift right 8
    loop {
        line = 0
        wait 6
        loop 8 {
            line = data.next()
            wait 6
        }
        line = 1
        wait 7
    }
}
