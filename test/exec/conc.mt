// mote: size --tasks --target attiny85
// doc.pdf's async fn main from "Concurrency", on the ATtiny85 (its pins,
// pcint.enable(btn) for the pin change, edge() for the change PCINT0
// senses, and no console): `spawn blink(gpio.pin(GP25).output())` is a
// statement. The site runs once and blink has no #[pool], so the spawn is
// always Ok and its Result, whose Busy would hold the affine Output, may
// be dropped (docs/async.md §6; test/types/ok_spawn_once.mt and its err_
// halves). The select's timer.after(1.h()) counts in four bytes
// (docs/exec.md §4).
use hal.{gpio, pcint, power, timer}

async fn blink(led: gpio.Output) {
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}

async fn main() {                       // on a part: set up, spawn, hand over to the executor
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)
    spawn blink(gpio.pin(PB0).output())
    loop {
        select {
            _ = btn.edge()          => power.reset(),
            _ = timer.after(1.h())  => {},
        }
    }
}
