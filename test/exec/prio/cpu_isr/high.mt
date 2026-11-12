// mote: size --events
// An isr-mode program of the cpu engine used from a high task (docs/exec.md
// §15.3, docs/program.md §17.11): every bit of the 9600-baud transmitter
// is a step of TIMER alarm 1's handler (tick0), which fires the push
// waker slot when the routine takes a word; the wake is routed by the
// waker alone to the high executor (PendSV) while thread mode's task
// spins and never awaits. high.run.sim decodes the text on GPIO1; on
// thread mode's executor the task would never run past its first push.
program uart_tx {
    clock 76_800.hz()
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

#[executor(priority = high)]
async fn talk() {
    let tx = uart_tx.load(line = GPIO1).start()
    for c in "Mote, high\n" {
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
