// mote: size --tasks --exec micro --exec 1=full
// The other way round, from the command line (--exec N=… wins over
// [core.N] exec, as --exec over [std] exec): core 0 on the micro executor,
// core 1's block on the full one with a task of its high executor, which
// answers core 1's own edge (GPIO5) by toggling GPIO2 while core 1's main
// counts time; core 0 blinks GPIO1 on its 1 ms tick.
use exec.full.Signal
use hal.{gpio, pcint, timer}
use hal.device.Edge

static KICK: Signal<u32> = Signal.new()

#[executor(priority = high)]
async fn control(out: gpio.Output) -> never {
    var o = out
    loop {
        _ = await KICK.wait()
        o.toggle()
    }
}

core 1 {
    #[isr(IO_IRQ_BANK0)]
    fn edge1() {
        IO_BANK0_INTR0 = IO_BANK0_PROC1_INTS0 as u32
        KICK.signal(1)
    }

    async fn main() -> never {
        let btn = gpio.pin(GPIO5).input(pullup)
        pcint.enable(&btn, Edge.Falling)
        spawn control(gpio.pin(GPIO2).output())
        let led = gpio.pin(GPIO4).output()
        loop {
            await timer.after(500.us())
            led.toggle()
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO1).output()
    loop {
        await timer.after(1.ms())
        led.toggle()
    }
}
