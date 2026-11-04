// mote: size --target attiny85
// The acceptance program of the micro executor (doc.pdf, "Concurrency":
// "heartbeat plus a debounced button on an ATtiny85 in <= 220 bytes of
// flash and <= 8 bytes of RAM including both task states"). async fn main
// is the heartbeat: it spawns the button task, then toggles PB0 every
// timer.after(500.ms()). The button task waits for a change of PB2
// (pin.edge, on PCINT0, which pcint.enable(btn) turns on for the pin),
// waits timer.after(20.ms()) for the bounce to settle, and toggles the
// relay on PB1 when the button reads pressed.
//
// RAM: each task's state is its tag and the count of its pending wait,
// one byte each (docs/async.md §2.2: a leaf wait is no level of its own);
// the executor keeps its ready mask and events in GPIOR0..2. 4 bytes.
// Flash: 200 bytes, within the goal of 220; docs/exec.md §8 says where they go.
// accept.run.sim presses the button and checks the relay's two toggles.
use hal.{gpio, pcint, timer}

async fn button() -> never {
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)
    let relay = gpio.pin(PB1).output()
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { relay.toggle() }
    }
}

async fn main() -> never {
    let led = gpio.pin(PB0).output()
    spawn button()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
