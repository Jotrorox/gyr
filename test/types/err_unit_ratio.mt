// mote: check
// A ratio needs two quantities of one unit.
fn f(d: Duration, c: Frequency) -> u64 {
    // error@+1: mismatched types: Duration / Frequency
    d / c
}

fn main() {}
