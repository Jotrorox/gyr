// mote: check
// The ATmega328P has what tier 1 needs (docs/deps.md §7).
use big

static var N: u8 = 0

fn main() -> never {
    N = big.size()
    loop {}
}
