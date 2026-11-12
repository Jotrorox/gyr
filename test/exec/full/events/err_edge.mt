// mote: size --events
// Two tasks wait for the same pin's edge: both are handed main's btn, so
// both register in its waker slot, and an edge would wake only one.
use hal.{gpio, pcint, timer}

async fn left(b: &gpio.Input) -> never {
    loop {
        await b.edge(falling)
    }
}

async fn right(b: &gpio.Input) -> never {
    loop {
        // error@+1: the event @hal.gpio.edge.EDGES[main:main.btn.bit] has two waiters: task right waits for it here, and task left can be waiting for it at the same time; an event wakes one waiter, so give its waits to one task and hand on what it sees through a Channel or a Signal (docs/exec.md §14.6)
        await b.edge(falling)
    }
}

async fn main() {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn, edge = falling)
    spawn left(&btn)
    spawn right(&btn)
    loop {
        await timer.after(1.s())
    }
}
