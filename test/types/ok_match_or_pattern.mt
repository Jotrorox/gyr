// mote: check
// Alternatives count case by case, inside tuples too.
enum C { R, G, B }

fn f(t: (C, bool)) -> u8 {
    match t {
        (C.R | C.G, true) => 0,
        (C.B, true) | (_, false) => 1,
    }
}
