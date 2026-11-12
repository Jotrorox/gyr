// mote: check --std ../../../std --target attiny85
// A tier 2 and a tier 1 package on the ATtiny85, a tier 0 part: each
// requirement it does not meet, and the tier, is an error at the use,
// naming what the part has, with a note at the package's mote.toml
// (docs/deps.md §7).
use fast
use soft

fn main() {
    let n = fast.lanes() as u16
    let h = soft.half(n)
}
