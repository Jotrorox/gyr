// mote: size --events
// Each task gets its own struct, and each struct a reference to its own
// Signal: the check follows the references main stored to the two
// Signals, one waiter each.
use exec.full.{Signal}

static S: Signal<u8> = Signal.new()
static T: Signal<u8> = Signal.new()
static var GOT: u8 = 0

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
    let a = Src { sig: &S }
    let b = Src { sig: &T }
    let c = a
    spawn waiter(&c)
    spawn waiter(&b)
}
