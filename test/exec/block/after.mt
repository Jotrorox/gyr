// mote: size --target attiny85
// doc.pdf, "Concurrency": "Code without an executor, and tests, call
// rx.read().block(), which spins on the spot". A plain fn main blocks on
// timer.after, which suspends on the executor's events (docs/exec.md
// §3.3): the loop starts the tick (the manifest's tick_start(), since the
// program binds hal.timer.tick's handler) and latches the events before
// each poll (exec.event.spin()), as the executor's round would.
// after.run.sim runs it: PB0 toggles every 31 ticks.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        timer.after(500.ms()).block()
        led.toggle()
    }
}
