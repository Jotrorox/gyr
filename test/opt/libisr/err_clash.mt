// mote: ir --target attiny85
// The program binds TIMER0_OVF and uses ticker, which binds it too: two
// handlers for one vector (docs/passes.md §2).
use ticker

static MINE: Atomic<bool> = Atomic.new(false)

#[isr(TIMER0_OVF)]
// error@+1: vector TIMER0_OVF has two handlers: own, and ticker.tick, which the program binds by using module ticker
fn own() { MINE.store(true) }

fn main() -> never {
    loop {
        if ticker.count() > 10 { PORTB.pb0 = 1 }
    }
}
