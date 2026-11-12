// mote: size --events --target attiny85
// The two-waiters check runs on the micro executor too (docs/exec.md
// §14.6): two tasks wait for pin changes on the ATtiny85, whose PCINT0
// does not say which pin changed, so both waits are its one event.
use hal.{gpio, pcint, timer}

async fn left() -> never {
    let b = gpio.pin(PB2).input(pullup)
    pcint.enable(b)
    loop {
        await b.edge()
    }
}

async fn right() -> never {
    let b = gpio.pin(PB3).input(pullup)
    pcint.enable(b)
    loop {
        // error@+1: the event @hal.gpio.edge.EDGE has two waiters: task right waits for it here, and task left can be waiting for it at the same time; an event wakes one waiter, so give its waits to one task and hand on what it sees through a Channel or a Signal (docs/exec.md §14.6)
        await b.edge()
    }
}

async fn main() {
    spawn left()
    spawn right()
    loop {
        await timer.after(1.s())
    }
}
