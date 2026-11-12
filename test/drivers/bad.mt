// mote: size --driver bad
// What a package's mote.toml must say, each refusal at its line
// (docs/drivers.md §1): nothing is built.
use bad

fn main() -> never { loop {} }
