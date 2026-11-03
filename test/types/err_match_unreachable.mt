// mote: check
// An arm the arms above it already cover is a mistake: often a misspelt
// variant or arms in the wrong order.
enum C { R, G, B }

fn f(c: C) -> u8 {
    match c {
        C.R => 0,
        _ => 1,
        // error@+1: this arm can never match: the arms above it cover every value it matches
        C.G => 2,
    }
}
