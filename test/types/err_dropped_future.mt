// mote: check
// A future nobody takes would never run (docs/async.md §10.1): a call of
// an async trait method as a statement, not awaited, blocked on, spawned,
// bound or passed on, is an error (test/async/err_dropped.mt: more places).
trait Tx { async fn write(&mut self, b: u8) }
struct S { n: u8 }
async fn write(s: &mut S, b: u8) { s.n = b }
async fn tick() {}

fn send<T: Tx>(t: &mut T) {
    t.write(1) // error@+0: the future of write is dropped: await it, call .block() on it, or spawn it
}

fn main() {
    var s = S { n: 0 }
    tick().block()
    send(&mut s)
    loop {
        if s.n == 0 { tick().block() }
        break
    }
}
