// mote: size --events
// Both cores await pin edges, each on its own executor: IO_IRQ_BANK0 is
// bound by both programs, so its vector leads to a stub that asks which
// core took it (docs/cores.md §2); each core's handler reads its own
// PROCn_INTS. Core 0 toggles GPIO1 on each falling edge of GPIO4, core 1
// toggles GPIO2 on each falling edge of GPIO5.
use hal.{gpio, pcint}
use hal.device.Edge

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        let btn = gpio.pin(GPIO5).input(pullup)
        pcint.enable(&btn, Edge.Falling)
        loop {
            await btn.edge(Edge.Falling)
            led.toggle()
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO1).output()
    let btn = gpio.pin(GPIO4).input(pullup)
    pcint.enable(&btn, Edge.Falling)
    loop {
        await btn.edge(Edge.Falling)
        led.toggle()
    }
}
