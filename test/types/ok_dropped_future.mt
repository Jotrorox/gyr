// mote: check
// What takes a future (docs/async.md §10.1): await, .block(), spawn, a
// binding; and `_ = f()`, which drops it on purpose
// (doc.pdf writes `_ =` for a value nobody wants, as in a select arm).
trait Tx { async fn write(&mut self, b: u8) }
struct S { n: u8 }
async fn write(s: &mut S, b: u8) { s.n = b }
async fn tick() {}

fn send<T: Tx>(t: &mut T) {
    t.write(1).block()
    _ = t.write(2)
}

async fn task(s: &mut S) {
    await tick()
    await s.write(3)
}

fn main() {
    var s = S { n: 0 }
    tick().block()
    send(&mut s)
    let f = tick()
    f.block()
    _ = tick()
}
