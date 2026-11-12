// mote: size --events
// Two tasks are handed one struct that holds a reference to a Signal: the
// reference is loaded from main's frame, where main stored it, so the
// check follows it to the Signal, whose one waiter slot both would use.
use exec.full.{Signal}

static S: Signal<u8> = Signal.new()
static var GOT: u8 = 0

struct Src {
    sig: &Signal<u8>,
}

async fn waiter(s: &Src) {
    loop {
        let v = await s.sig.wait() // error@+0: the event @S.waiter has two waiters: task waiter#2 waits for it here, and task waiter can be waiting for it at the same time; an event wakes one waiter, so give its waits to one task and hand on what it sees through a Channel or a Signal (docs/exec.md §14.6)
        GOT = v
    }
}

async fn main() {
    let src = Src { sig: &S }
    spawn waiter(&src)
    spawn waiter(&src)
}
