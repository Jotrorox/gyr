// mote: check --target attiny85
// The buffer formatter is Tier 1 (docs/fmt.md §9.4): a program that
// formats is refused on a part without datastacks, by the capability
// rule, at its first format call.
use fmt

fn main() {
    var line: [u8; 16] = [0; 16]
    let seq: u16 = 7
    // error@+1: fmt.write cannot be used on the attiny85: the buffer formatter needs datastacks, and the attiny85 does not have datastacks (its CAPS, docs/manifest.md §17); on a Tier 0 part, log through fmt.logger
    let n = fmt.write(&mut line, "seq {}", seq)
    let m = fmt.write(&mut line, "again {}", seq)
}
