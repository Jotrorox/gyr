// mote: check
// A dropped future in each place a statement's value is discarded
// (docs/async.md §10.1): a statement, the last statement of a function
// that gives nothing, a loop's body, an if without else; and `_ =`, the
// drop on purpose, refuses an affine value.
trait Tx { async fn write(&mut self, b: u8) }
struct S { n: u8 }
affine struct H { x: u8 }
async fn write(s: &mut S, b: u8) { s.n = b }
async fn tick() {}

fn send<T: Tx>(t: &mut T) {
    t.write(1) // error@+0: the future of write is dropped: await it, call .block() on it, or spawn it
}

fn main() {
    var s = S { n: 0 }
    tick() // error@+0: the future of tick is dropped: await it, call .block() on it, or spawn it
    send(&mut s)
    while s.n > 9 { tick() } // error@+0: the future of tick is dropped: await it, call .block() on it, or spawn it
    loop {
        if s.n == 0 { tick() } // error@+0: the future of tick is dropped: await it, call .block() on it, or spawn it
        break
    }
    _ = H { x: 1 } // error@+0: H is affine and cannot be dropped with '_ ='; pass it on, close it or call .leak()
    (tick()) // error@+0: the future of tick is dropped: await it, call .block() on it, or spawn it
}
