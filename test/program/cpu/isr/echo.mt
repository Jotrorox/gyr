// mote: check --programs
// Two programs in isr mode at once (docs/program.md §17.11), at 2400 baud
// on the ATmega328P, where a step takes some 650 cycles of the other's
// (rx.mt receives at 9600 alone; the RP2 parts echo at 9600): a
// receiver on PB0, slot 0, Timer1's compare A, polling for the start bit
// every quarter of the time to its first sample, and the transmitter on
// PB1, slot 1, compare B. main pops each byte and pushes it back;
// test/program/cpu/isr.sh feeds PB0 from a script's UART and decodes PB1.
program uart_rx {
    clock 19_200.hz()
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

program uart_tx {
    clock 19_200.hz()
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

async fn main() {
    let rx = uart_rx.load(line = PB0).start()
    let tx = uart_tx.load(line = PB1).start()
    loop {
        let c = await rx.data.pop()
        await tx.data.push((c as u16) << 1)
    }
}
