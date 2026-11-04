// mote: check
// doc.pdf: an ISR "cannot touch a plain static var" (docs/calls.md §2).
// Reading counts as touching; one error per static and function; the
// path from the ISR names the static last. A Pool grows through push with
// no lock, so it is refused as well.
static var count: u8 = 0
static var buf: [u8; 4] = [0, 0, 0, 0]
static pool: Pool(u8, 4) = Pool.new()

#[isr(TIMER0_OVF)]
fn tick() {
    // error@+1: ISR 'tick' touches static var 'count' (tick -> count); data an ISR shares must be an Atomic<T> or a Critical<T>
    count = count +% 1
    // error@+1: ISR 'tick' touches static var 'buf' (tick -> buf); data an ISR shares must be an Atomic<T> or a Critical<T>
    let b = buf[0]
}

#[isr(PCINT0)]
fn edge() {
    // error@+1: ISR 'edge' touches the Pool 'pool' (edge -> pool); data an ISR shares must be an Atomic<T> or a Critical<T>
    let n = pool[0]
}

fn main() -> never {
    loop { count = buf[1] }
}
