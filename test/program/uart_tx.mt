// mote: check --programs --target rp2040
// A UART transmitter, 8N1 at 115200 baud: 8 cycles a bit at 921.6 kHz.
// The start bit is `line = 0`, `wait 6` and the counted loop's setup
// cycle (8); each data bit is the assignment, `wait 6` and the loop's
// branch (8); the stop bit 1 + 7. 80 cycles = 10 bits.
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
