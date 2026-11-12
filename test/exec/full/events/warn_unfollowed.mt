// mote: size --events
// The struct a task is handed is chosen at run time, so the check cannot
// tell which Signal it waits for: the wait is listed as not followed, and
// warned about, since it is not checked (an error with --strict-events,
// err_strict.mt).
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
        let v = await s.sig.wait()
        GOT = v
    }
}

async fn main() {
    let srcs = [Src { sig: &S }, Src { sig: &T }]
    spawn waiter(&srcs[WHICH & 1])
}
