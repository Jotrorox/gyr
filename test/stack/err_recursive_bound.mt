// mote: stack --sim --target attiny85
// A cycle that closes through a trait bound's method is one the front end
// cannot see (docs/calls.md §3): `run` calls `s.step` through the bound of
// S, which resolves to `step` only at instantiation. mote stack refuses it
// (docs/stack.md §2).
trait Step {
    fn step(&self, n: u8) -> u8
}

struct Down { k: u8 }

// error@+1: recursion without a bound: step calls run<Down>, which calls step; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn step(d: &Down, n: u8) -> u8 { if n == 0 { d.k } else { run(d, n - 1) } }

// error@+1: recursion without a bound: run<Down> calls step, which calls run<Down>; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn run<S: Step>(s: &S, n: u8) -> u8 { s.step(n) +% 1 }

static var out: u8 = 0

fn main() {
    let d = Down { k: 1 }
    out = run(&d, 3)
}
