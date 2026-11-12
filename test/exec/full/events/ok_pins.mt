// mote: size --events
// Two tasks, two pins: each handle is its task's own, so the two waits
// are two events (pins are claimed once and their handles are affine).
use hal.{gpio, pcint, timer}

async fn button(b: gpio.Input) -> never {
    loop {
        await b.edge(falling)
    }
}

async fn main() {
    let a = gpio.pin(GPIO2).input(pullup)
    let c = gpio.pin(GPIO3).input(pullup)
    pcint.enable(a, edge = falling)
    pcint.enable(c, edge = falling)
    spawn button(a)
    spawn button(c)
    loop {
        await timer.after(1.s())
    }
}
