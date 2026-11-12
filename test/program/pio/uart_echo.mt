// mote: check --programs --target rp2040
// A UART on two PIO programs (docs/program.md §15): uart_rx samples
// GPIO1 in the middle of each bit and pushes the byte to the CPU,
// uart_tx shifts a byte out on GPIO0, both 8N1 at 115200 baud, 8 cycles
// a bit at 921.6 kHz (a divisor of 135 + 162/256 from 125 MHz: 921 605
// Hz). main echoes every byte the receiver pops to the transmitter;
// test/sim/pio/timing.sh feeds GPIO1 with a script's UART, decodes GPIO0.
//
// uart_tx: the word is the byte shifted left once, so its bit 0 is the
// start bit and 9 bits shift out right; `line = 1` before the loop is the
// idle line. The start bit is `line = data.next()`, `wait 6` and the
// counted loop's setup (8 cycles); each data bit the same 1 + 6 and the
// loop's jump (8); the stop bit 1 + 7. An empty FIFO stalls the start
// bit's `out` with the line high.
program uart_tx {
    clock 921_600.hz()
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

// uart_rx: the start bit's falling edge, then 1 + 10 + 1 cycles (the
// wait, its 10, the loop's setup) to the middle of bit 0, 1.5 bits after
// the edge; a bit every 8 cycles (push, wait 6, the jump); then the stop
// bit, high. Bits come in at the top (shift right), so the byte is the
// word's top 8 bits, which pop() shifts down.
program uart_rx {
    clock 921_600.hz()
    in line: 1 pin
    out data: u8 shift right 8
    loop {
        wait line == 0
        wait 10
        loop 8 {
            data.push(line)
            wait 6
        }
        wait line == 1
    }
}

fn main() -> never {
    let tx = uart_tx.load(line = GPIO0).start()
    let rx = uart_rx.load(line = GPIO1).start()
    loop {
        let c = rx.data.pop().block()
        tx.data.push((c as u16) << 1).block()
    }
}
