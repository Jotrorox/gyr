// mote: build --strict-events -o /dev/null
// warn_unfollowed.mt with --strict-events: the wait the check cannot
// follow is an error (docs/exec.md §14.6).
use exec.full.{Signal}

static S: Signal<u8> = Signal.new()
static T: Signal<u8> = Signal.new()
static var GOT: u8 = 0
static var WHICH: usize = 0

struct Src {
    sig: &Signal<u8>,
}

async fn waiter(s: &Src) {
    loop {
        let v = await s.sig.wait() // error@+0: the two-waiters check cannot tell which event this wait registers in (a reference it does not follow), and --strict-events refuses an unchecked wait (docs/exec.md §14.6)
        GOT = v
    }
}

async fn main() {
    let srcs = [Src { sig: &S }, Src { sig: &T }]
    spawn waiter(&srcs[WHICH & 1])
}
