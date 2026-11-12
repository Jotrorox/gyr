// mote: size --traps
// mote size --traps lists every .block() the program keeps, also the one
// async lowering makes a plain call (docs/async.md §10, docs/passes.md §7):
// doc.pdf: ".block() … spins on the spot and is reported by mote size".
// The program is block_plain.mt.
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
