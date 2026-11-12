// mote: check --programs
// `wait irq N` in isr mode (docs/program.md §17.11): pace raises flag 1
// at each pulse it ends on PB1; echo, the other program in isr mode,
// looks for the flag from the timer every two round trips, clears it and
// answers with a pulse on PB2. The flags of the programs in isr mode are
// one byte, which the runtime hands from step to step. irq.run.sim counts
// the pulses.
program pace {
    clock 76_800.hz()
    out a: 1 pin
    loop {
        a = 1
        wait 20
        a = 0
        irq 1
        wait 20
    }
}

program echo {
    clock 76_800.hz()
    out b: 1 pin
    loop {
        wait irq 1
        b = 1
        wait 10
        b = 0
    }
}

async fn main() {
    let p = pace.load(a = PB1).start()
    let e = echo.load(b = PB2).start()
}
