// mote: stack --sim --target attiny85
// Recursion is forbidden unless annotated (doc.pdf; docs/stack.md §2).
static var out: u16 = 0

// error@+1: recursion without a bound: fib calls fib; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn fib(k: u8) -> u16 {
    if k < 2 { k as u16 } else { fib(k - 1) +% fib(k - 2) }
}

fn main() { out = fib(10) }
