// mote: stack
// A priority executor on each core: each core's program spawns a control
// task at the high level, which runs in that core's PendSV (bound by both
// programs, so through the dispatch stub: docs/cores.md §2), while a task
// of its thread mode spins and never awaits. Each core's edge (GPIO4 for
// core 0, GPIO5 for core 1) is answered by its control task, which
// toggles GPIO1 (core 0) or GPIO2 (core 1).
use exec.full.Signal
use hal.{gpio, pcint}
use hal.device.Edge

static KICK0: Signal<u32> = Signal.new()
static KICK1: Signal<u32> = Signal.new()
static SPIN0: Atomic<u32> = Atomic.new(0)
static SPIN1: Atomic<u32> = Atomic.new(0)

#[isr(IO_IRQ_BANK0)]
fn edge0() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    KICK0.signal(1)
}

#[executor(priority = high)]
async fn control0(out: gpio.Output) -> never {
    var o = out
    loop {
        let _ = await KICK0.wait()
        o.toggle()
    }
}

#[executor(priority = high)]
async fn control1(out: gpio.Output) -> never {
    var o = out
    loop {
        let _ = await KICK1.wait()
        o.toggle()
    }
}

async fn crunch0() -> never {
    loop {
        SPIN0.add(1)
    }
}

async fn crunch1() -> never {
    loop {
        SPIN1.add(1)
    }
}

core 1 {
    #[isr(IO_IRQ_BANK0)]
    fn edge1() {
        IO_BANK0_INTR0 = IO_BANK0_PROC1_INTS0 as u32
        KICK1.signal(1)
    }

    async fn main() {
        let btn = gpio.pin(GPIO5).input(pullup)
        pcint.enable(&btn, Edge.Falling)
        btn.leak()
        spawn control1(gpio.pin(GPIO2).output())
        spawn crunch1()
    }
}

async fn main() {
    let btn = gpio.pin(GPIO4).input(pullup)
    pcint.enable(&btn, Edge.Falling)
    btn.leak()
    spawn control0(gpio.pin(GPIO1).output())
    spawn crunch0()
}
