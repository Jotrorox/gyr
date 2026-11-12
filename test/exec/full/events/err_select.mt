// mote: size --events
// main's select has an arm on the Signal another task waits for.
use exec.full.{Signal}
use hal.timer

static GO: Signal<u8> = Signal.new()

async fn waiter() -> never {
    loop {
        // error@+1: the event @GO.waiter has two waiters: task waiter waits for it here, and task main can be waiting for it at the same time; an event wakes one waiter, so give its waits to one task and hand on what it sees through a Channel or a Signal (docs/exec.md §14.6)
        let _ = await GO.wait()
    }
}

async fn main() {
    spawn waiter()
    loop {
        let _ = select {
            v = GO.wait() => v,
            _ = timer.after(1.s()) => 0,
        }
    }
}
