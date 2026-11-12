// mote: size --events
// Three levels (docs/exec.md §15): the control task of motor.mt at the
// high level (PendSV), a logger at the mid level (SPARE_IRQ_0) that every
// 50 us spends some 300 us counting with GPIO15 high, and a task of
// thread mode that spins and never awaits. An edge of GPIO2 that comes
// while the logger counts preempts it as it would preempt thread mode:
// GPIO25 toggles within the bound of motor.run.sim (three.run.sim), and
// the logger's windows go on around it.
use exec.full.{Signal}
use hal.{gpio, timer}

static KICK: Signal<u32> = Signal.new()
static SPINS: Atomic<u32> = Atomic.new(0)
static COUNTED: Atomic<u32> = Atomic.new(0)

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

#[executor(priority = mid)]
async fn logger(busy: gpio.Output) -> never {
    var b = busy
    loop {
        await timer.after(50.us())
        b.set_high()
        var i: u32 = 0
        while i < 2000 {
            COUNTED.add(1)
            i += 1
        }
        b.set_low()
    }
}

async fn crunch() -> never {
    loop {
        SPINS.add(1)
    }
}

async fn main() {
    gpio.pin(GPIO2).input(pullup).leak()
    IO_BANK0_PROC0_INTE0 = 1 << 10
    NVIC_ISER.io_irq_bank0 = 1
    spawn control(gpio.pin(GPIO25).output())
    spawn logger(gpio.pin(GPIO15).output())
    spawn crunch()
}
