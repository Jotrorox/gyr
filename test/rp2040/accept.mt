// mote: size
// test/exec/accept (doc.pdf's Phase 1 acceptance program) on the RP2040
// (docs/exec.md §13): async main blinks GPIO25 every 500 ms, a spawned
// task debounces a button on GPIO2 and toggles a relay on GPIO15; the
// micro executor's tick is TIMER's alarm 0, its sleep WFI.
use hal.{gpio, pcint, timer}

async fn button() -> never {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn)
    let relay = gpio.pin(GPIO15).output()
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { relay.toggle() }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    spawn button()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
