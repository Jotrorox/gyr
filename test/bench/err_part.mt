// mote: check --target attiny85
// #[bench] needs a host's cycle counter (docs/tools.md §2.9): on a part
// it is an error at the attribute, in mote check too.
#[bench] // error@+0: #[bench] needs a host's cycle counter (docs/tools.md §2.9); on a part, mote timing and mote sim --profile count cycles
fn b() {}

fn main() {}
