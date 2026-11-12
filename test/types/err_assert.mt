// mote: check
// assert takes a bool, not a number (docs/tools.md §2.3).
fn main() {
    assert(1) // error@+0: expected bool, found integer literal
}
