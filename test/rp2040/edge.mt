// mote: size
// test/exec/block/edge on the RP2040 (docs/exec.md §3.3, §13): .block()
// on pin.edge in a plain fn main, the pin's interrupt turned on by
// pcint.enable (bank 0's edges, both of them for `change`); GPIO25
// toggles when GPIO2 reads low after a change.
use hal.{gpio, pcint}

fn main() -> never {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn)
    let led = gpio.pin(GPIO25).output()
    loop {
        btn.edge().block()
        if btn.is_low() { led.toggle() }
    }
}
