// mote: stack
// A handler of each program on one line: core 0's and core 1's own
// #[isr(IO_IRQ_BANK0)], each counting the edges its core's PROCn_INTS shows
// into a Signal its executor's task awaits (docs/cores.md §2).
use hal.{gpio, pcint}
use hal.device.Edge
use exec.full.Signal

static EDGE0: Signal<u32> = Signal.new()
static EDGE1: Signal<u32> = Signal.new()

#[isr(IO_IRQ_BANK0)]
fn edge0() {
    let s = IO_BANK0_PROC0_INTS0 as u32
    IO_BANK0_INTR0 = s
    EDGE0.signal(s)
}

core 1 {
    #[isr(IO_IRQ_BANK0)]
    fn edge1() {
        let s = IO_BANK0_PROC1_INTS0 as u32
        IO_BANK0_INTR0 = s
        EDGE1.signal(s)
    }

    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        let btn = gpio.pin(GPIO5).input(pullup)
        pcint.enable(&btn, Edge.Falling)
        loop {
            _ = await EDGE1.wait()
            led.toggle()
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO1).output()
    let btn = gpio.pin(GPIO4).input(pullup)
    pcint.enable(&btn, Edge.Falling)
    loop {
        _ = await EDGE0.wait()
        led.toggle()
    }
}
