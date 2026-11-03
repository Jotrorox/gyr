// mote: check
enum C { R, G }

fn f(c: C, x: u8) -> u8 {
    match (c, x) {
        (C.R, 1) => 0,
        (C.G, _) => 1,
        // error@+1: this arm can never match: the arms above it cover every value it matches
        (C.R, 1) => 2,
        _ => 3,
    }
}
