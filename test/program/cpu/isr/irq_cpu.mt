// mote: check --programs
// A flag raised from the CPU for a program in isr mode (docs/program.md
// §4, §17.11.3): its `wait irq 0` is polled from the timer, and main's
// irq_set(0) raises flag 0 of the byte the programs in isr mode share,
// once a millisecond, five times; each raise is answered by a pulse on
// PB2, which irq_cpu.run.sim counts.
use hal.timer

program answer {
    clock 76_800.hz()
    out b: 1 pin
    loop {
        wait irq 0
        b = 1
        wait 10
        b = 0
    }
}

async fn main() {
    let h = answer.load(b = PB2).start()
    var i: u8 = 0
    while i < 5 {
        h.irq_set(0)
        await timer.after(1.ms())
        i += 1
    }
}
