// mote: size
// test/exec/timeout on the RP2040 (docs/exec.md §13): a select of
// btn.edge() and timer.after(2.s()); a press within 2 s toggles GPIO25,
// 2 s without one toggles GPIO15.
use hal.{gpio, pcint, timer}

async fn main() -> never {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn)
    let led = gpio.pin(GPIO25).output()
    let idle = gpio.pin(GPIO15).output()
    loop {
        let pressed = select {
            _ = btn.edge() => true,
            _ = timer.after(2.s()) => false,
        }
        if pressed { led.toggle() } else { idle.toggle() }
    }
}
