// mote: check --programs
// A 1200-baud UART transmitter on the ATtiny85 at 8 MHz, in isr mode by
// the rule (docs/program.md §17.11): its pin events are 8 program cycles
// apart, 6667 core cycles, over the minimum of 924. Each bit is a step of
// Timer1's compare A, 8 bits at clk/64 (8 µs ticks; a bit is 104 ticks
// and 1/6, carried in the fraction), its own prescaler; between them the
// core sleeps in idle. uart_tx.run.sim decodes it.
use hal.timer

program uart_tx {
    clock 9_600.hz()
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
    let tx = uart_tx.load(line = PB1).start()
    await timer.after(5.ms())
    for c in "t85 isr\n" {
        await tx.data.push((c as u16) << 1)
    }
}
