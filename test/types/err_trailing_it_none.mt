// mote: check
// `it` names the one value a block is given; a block for a function that
// passes none has no `it`.
fn twice(f: fn()) {
    f()
    f()
}

fn main() {
    // error@+1: 'it' names the one value a block is given, but this block is given none
    twice() { let w: u8 = it }
}
