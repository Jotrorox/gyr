// mote: size --target attiny85
// doc.pdf's with_timeout(d, fut) is not in Phase 1 (docs/exec.md §11); on
// the micro executor it is "limited to a single wait", which is a select
// of that wait and timer.after(d), and that is what a program writes:
// here a press within 2 s toggles PB0, and 2 s without one toggles PB1.
// timeout.run.sim runs both.
use hal.{gpio, pcint, timer}

async fn main() -> never {
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)
    let led = gpio.pin(PB0).output()
    let idle = gpio.pin(PB1).output()
    loop {
        let pressed = select {
            _ = btn.edge() => true,
            _ = timer.after(2.s()) => false,
        }
        if pressed { led.toggle() } else { idle.toggle() }
    }
}
