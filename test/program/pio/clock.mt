// mote: size --target rp2350
// set_clock at run time (docs/program.md §14): a 9600-baud transmitter's
// clock halved before its first word, so it sends at 4800 baud; on PIO
// that is CLKDIV. cpu/compare.sh runs it beside the cpu engine's runs of
// the same body in isr mode (cpu/isr/clock_run.mt, cpu/rp2040/clock/ and
// cpu/rp2350/clock/), which rescale their step tables: the same text at
// 4800 baud, every edge of each frame at the PIO's offset from its start
// bit within isr mode's tolerance.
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
    let tx = uart_tx.load(line = GPIO16).start()
    tx.set_clock(38_400.hz())           // half the clock: 4800 baud
    for c in "Hi!\n" {
        await tx.data.push((c as u16) << 1)
    }
}
