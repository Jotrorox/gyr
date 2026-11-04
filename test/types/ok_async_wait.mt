// mote: check
// Atomic<bool>.wait() is the leaf wait: a future, ready once the flag is
// set (docs/async.md §9). It can be awaited, or blocked on outside async.
static READY: Atomic<bool> = Atomic.new(false)

async fn ready() { await READY.wait() }
fn spin() { READY.wait().block() }
