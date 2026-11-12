// mote: size --tasks
// The motor-control shape of docs/exec.md §15 (doc.pdf: "#[executor(priority
// = high)] async fn motor() places that task on a second executor that the
// compiler creates inside the software interrupt the manifest names"): a
// pin interrupt hands a Signal to the control task, which runs at the
// high level, in PendSV, while a task of thread mode spins and never
// awaits. The control task's first action, a toggle of GPIO25, comes a
// bounded number of cycles after the edge (motor.run.sim); spin.mt is the
// same program without the attribute, whose control task never runs.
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

#[executor(priority = high)]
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
