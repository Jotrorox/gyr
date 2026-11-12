// mote: size --events
// A mid task that waits for a PIO push (docs/exec.md §15.3, docs/program.md
// §14): the TX FIFO holds four words, so most pushes of the text wait in
// the state machine's waker slot, which the PIO's interrupt module fires
// (hal.engines.pio.irq0), and the wake is routed by the waker alone to
// the mid executor (SPARE_IRQ_0) while thread mode's task spins and never
// awaits. pio_mid.run.sim decodes the text on GPIO0; on thread mode's
// executor the task would never run past the fifth push.
use hal.timer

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

static SPINS: Atomic<u32> = Atomic.new(0)

#[executor(priority = mid)]
async fn talk() {
    let tx = uart_tx.load(line = GPIO0).start()
    await timer.after(100.us())
    for c in "Mote at the mid level\n" {
        await tx.data.push((c as u16) << 1)
    }
}

// A busy computation: it never gives thread mode's executor back.
async fn crunch() -> never {
    loop {
        SPINS.add(1)
    }
}

async fn main() {
    spawn talk()
    spawn crunch()
}
