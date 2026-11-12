// mote: check --std ../../../std --target atmega328p
// The ATmega328P is tier 1: the soft package fits it, the fast one does
// not (docs/deps.md §7).
use fast
use soft

fn main() {
    let n = fast.lanes() as u16
    let h = soft.half(n)
}
