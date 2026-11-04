// mote: ir
// Cancelling a task drops what it owns at its await; an affine value
// with no close or release function cannot be dropped soundly, so the
// cancellable task is refused at the await where it would be.
affine struct Token { id: u8 }

fn make() -> Token { Token { id: 1 } }

static GO: Atomic<bool> = Atomic.new(false)

async fn keep(t: Token) {
    // error@+1: cancelling keep at point 0 would drop 't' of affine type Token, which has no close or release function in its module
    await GO.wait()
    t.leak()
}

async fn main() {
    let h = await spawn keep(make())
    h.cancel()
}
