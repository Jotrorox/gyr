// mote: stack --target rp2350
// f32 in a high task on the M33 (docs/exec.md §15.5, docs/stack.md §10.1):
// the FPU's lazy stacking keeps an interrupted FP context, so in an image
// that uses the FPU every exception frame is the extended one, 108 bytes
// with its realignment, PendSV's included, and each priority adds one.
use exec.full.{Signal}
use hal.gpio

static KICK: Signal<f32> = Signal.new()
static OUT: Atomic<u32> = Atomic.new(0)

#[isr(IO_IRQ_BANK0)]
fn edge() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    let e: f32 = 1.5
    KICK.signal(e)
}

#[executor(priority = high)]
async fn control() -> never {
    var gain: f32 = 0.25
    let half: f32 = 0.5
    loop {
        let e = await KICK.wait()
        gain = gain * half + e
        OUT.store(gain as u32)
    }
}

async fn main() {
    gpio.pin(GPIO2).input(pullup).leak()
    IO_BANK0_PROC0_INTE0 = 1 << 10
    NVIC_ISER.io_irq_bank0 = 1
    spawn control()
}
