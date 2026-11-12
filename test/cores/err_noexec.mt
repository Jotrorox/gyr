// mote: size
// A core block of statements runs no executor (docs/cores.md §2): a pin's
// edge, whose handler wakes an executor, cannot be waited for there; the
// error says how to give the core one.
use hal.{gpio, pcint}
use hal.device.Edge

// error@+1: core 1 uses hal.gpio.edge, whose interrupt handler changed would wake an executor, and the core's block runs none: use the .block() forms, or give the core an executor of its own, core 1 { async fn main() { … } } (docs/cores.md §2)
core 1 {
    let btn = gpio.pin(GPIO5).input(pullup)
    pcint.enable(&btn, Edge.Falling)
    loop {
        btn.edge(Edge.Falling).block()
    }
}

fn main() -> never {
    loop {}
}
