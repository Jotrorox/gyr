// mote: size --target attiny85
// doc.pdf, "Concurrency": ".block() is allowed only outside an executor".
// On a wait of the micro executor's events (timer.after, pin.edge) it
// would also never end there: the executor's round is what latches the
// events, and a poll that spins keeps the round from coming
// (docs/exec.md §3.3). A program with async fn main runs on it, so such a
// block, here in a plain fn its main calls, is an error (in an async fn
// the type checker already refuses .block()).
use hal.{gpio, timer}

fn pause() {
    // error@+1: .block() on hal.timer.after, a wait on the micro executor's events, is allowed only outside an executor, and this program runs async fn main on it; await it instead
    timer.after(20.ms()).block()
}

async fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        pause()
        led.toggle()
        await timer.after(500.ms())
    }
}
