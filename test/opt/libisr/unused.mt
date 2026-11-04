// mote: ir --target attiny85 -v
// The program loads ticker but calls none of its functions: its handler
// is not bound, and the program may bind TIMER0_OVF itself
// (docs/passes.md §2).
use ticker

static MINE: Atomic<bool> = Atomic.new(false)

#[isr(TIMER0_OVF)]
fn own() { MINE.store(true) }

fn main() -> never {
    loop {
        if MINE.load() { PORTB.pb0 = 1 }
    }
}
