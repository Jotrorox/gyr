// mote: build --target attiny85
// pin.edge waits for the pin change interrupt's handler to record a
// change, but does not turn the interrupt on; pcint.enable(btn) does. A
// program that waits on an edge and keeps nothing that turns PCINT0 on
// would build and hang in its first wait, so the reach pass refuses it
// (docs/exec.md §5, docs/passes.md §2). This is accept.mt without its
// pcint.enable(btn), and a second wait written as gpio.edge(pin).
use hal.{gpio, timer}

async fn button() -> never {
    let btn = gpio.pin(PB2).input(pullup)
    let relay = gpio.pin(PB1).output()
    loop {
        // error@+1: this wait on a pin change never ends: nothing in the program turns PCINT0 on; call hal.pcint's pcint.enable(btn) first
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { relay.toggle() }
    }
}

async fn door() -> never {
    let sensor = gpio.pin(PB3).input(pullup)
    loop {
        // error@+1: this wait on a pin change never ends: nothing in the program turns PCINT0 on; call hal.pcint's pcint.enable(sensor) first
        await gpio.edge(sensor)
    }
}

async fn main() -> never {
    let led = gpio.pin(PB0).output()
    spawn button()
    spawn door()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
