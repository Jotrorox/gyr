// mote: size --events
// A pool of two instances waits for one Signal: both instances can be
// waiting at once, and the Signal has one waker slot.
use exec.full.{Signal}
use hal.timer

static GO: Signal<u8> = Signal.new()

#[pool(2)]
async fn worker() -> never {
    loop {
        // error@+1: the event @GO.waiter has two waiters: task worker runs 2 instances (#[pool(2)]), and each can wait for it at once; an event wakes one waiter (docs/exec.md §14.6)
        let _ = await GO.wait()
    }
}

async fn main() {
    let _ = spawn worker()
    let _ = spawn worker()
    loop {
        await timer.after(1.s())
        GO.signal(1)
    }
}
