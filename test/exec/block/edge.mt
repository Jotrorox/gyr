// mote: size --target attiny85
// .block() on pin.edge in a plain fn main (docs/exec.md §3.3): the
// program turns on the pin's change interrupt (pcint.enable), which binds
// hal.gpio.edge's handler, and blocks on btn.edge(): the loop latches the
// events before each poll, so the first change after the wait began ends
// it, and a change before it does not count. No timer is started (the
// tick's handler is not bound). edge.run.sim presses the button.
use hal.{gpio, pcint}

fn main() -> never {
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)
    let led = gpio.pin(PB0).output()
    loop {
        btn.edge().block()
        if btn.is_low() { led.toggle() }
    }
}
