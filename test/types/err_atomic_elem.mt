// mote: check
// An Atomic<T> or a Critical<T> holds what the AVR moves with interrupts
// masked: an integer, a bool, a unit quantity or a bits value (docs/exec.md
// §12); an aggregate is not in Phase 1.
struct P { a: u8, b: u8 }

// error@+1: Critical<T> holds an integer, a bool, a unit quantity or a bits value in Phase 1, not P
static c: Critical<P> = Critical.new(P { a: 1, b: 2 })

fn main() {}
