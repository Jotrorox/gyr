// mote: ir --verify
// .block() on a call that never suspends (docs/async.md §10): write has
// no await, so `future @write(…)` and `block` are the call, and write is
// a plain function (no state, no poll); `wait_flag` suspends, so its block
// stays the poll loop. block_plain_traps.mt: mote size still lists both.
static var OUT: u8 = 0
static READY: Atomic<bool> = Atomic.new(false)

trait Tx { async fn write(&mut self, b: u8) }
struct S { m: u8 }
async fn write(s: &mut S, b: u8) { OUT = b +% s.m }
async fn wait_flag() { await READY.wait() }

fn put<T: Tx>(t: &mut T, b: u8) { t.write(b).block() }

fn main() {
    var s = S { m: 3 }
    put(&mut s, 5)
    wait_flag().block()
}
