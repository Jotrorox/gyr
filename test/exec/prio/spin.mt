// mote: check
// motor.mt without #[executor(priority = high)] (docs/exec.md §15.8): the
// control task is a task of thread mode like the spinning one, which
// never awaits, so the executor never polls it again and the edges'
// signals wait forever (spin.run.sim: GPIO25 never toggles).
use exec.full.{Signal}
use hal.gpio

static KICK: Signal<u32> = Signal.new()
static SPINS: Atomic<u32> = Atomic.new(0)

// GPIO2's falling edge: acknowledge it, hand on the signal.
#[isr(IO_IRQ_BANK0)]
fn edge() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    KICK.signal(1)
}

async fn control(out: gpio.Output) -> never {
    var o = out
    loop {
        let _ = await KICK.wait()
        o.toggle()
    }
}

// A busy computation: it never gives the thread executor back.
async fn crunch() -> never {
    loop {
        SPINS.add(1)
    }
}

async fn main() {
    gpio.pin(GPIO2).input(pullup).leak()
    IO_BANK0_PROC0_INTE0 = 1 << 10   // GPIO2: falling edge
    NVIC_ISER.io_irq_bank0 = 1
    spawn control(gpio.pin(GPIO25).output())
    spawn crunch()
}
