// mote: size
// The Phase 1 acceptance program (test/exec/accept.mt, test/hw/attiny85/
// accept) on the Uno: the heartbeat on its LED (PB5, D13), the button
// between PB0 (D8) and GND (pulled up), the relay on PB1 (D9). The same
// source as the Digispark's but for the pins; docs/hw.md §10 says what
// its size is against doc.pdf's 220 B / 8 B, which was stated for the
// ATtiny85.
use hal.{gpio, pcint, timer}

async fn button() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    pcint.enable(btn)
    let relay = gpio.pin(PB1).output()
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { relay.toggle() }
    }
}

async fn main() -> never {
    let led = gpio.pin(PB5).output()
    spawn button()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
