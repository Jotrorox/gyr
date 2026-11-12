// mote: size
// test/program/pio/clock.mt's transmitter on the cpu engine, in isr mode:
// set_clock(38_400.hz()) rescales its step table (docs/program.md
// §17.11.7), so it sends at 4800 baud; compare.sh checks its frames
// against the PIO's.
program uart_tx {
    clock 76_800.hz()                   // 8 program cycles a bit: 9600 baud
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
    let tx = uart_tx.load(line = PB0).start()
    tx.set_clock(38_400.hz())           // half the clock: 4800 baud
    for c in "Hi!\n" {
        await tx.data.push((c as u16) << 1)
    }
}
