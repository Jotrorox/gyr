// mote: check --target attiny85
// The ATtiny85 has no data stacks (CAPS.datastacks is false: 512 bytes
// of RAM, tier 0): a growing array is an error that names the part
// (docs/stacks.md §5).
fn main() {
    // error@+1: 'xs' needs a data stack, and the attiny85 has none (CAPS.datastacks is false): use [T; ..N]
    var xs: [u8; >..] = []
    xs.push(1)
}
