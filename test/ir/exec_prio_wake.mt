// mote: ir --verify --target rp2040
// A wake across executors after the passes (docs/exec.md §15.3): the
// ISR's signal fires the waker slot of the high task, and wake_bits has
// become an atomic_or into each executor's ready mask, @exec.ready for
// thread mode's and @exec.ready.high, the second followed by the store to
// ICSR that pends PendSV when its bits are there; PendSV's handler,
// exec.full.run_high, takes its mask with an atomic_swap and polls the
// task. The levels' start writes SHPR3.
use exec.full.{Signal}

static KICK: Signal<u8> = Signal.new()

#[isr(IO_IRQ_BANK0)]
fn edge() {
    KICK.signal(1)
}

#[executor(priority = high)]
async fn control() -> never {
    loop {
        let _ = await KICK.wait()
    }
}

async fn main() {
    spawn control()
}
