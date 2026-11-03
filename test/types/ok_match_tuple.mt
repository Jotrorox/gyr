// mote: check
// Tuples and structs are taken apart: covering every combination is
// exhaustive without a '_' arm.
enum C { R, G }
struct P { a: C, b: bool }

fn both(t: (bool, bool)) -> u8 {
    match t {
        (true, _) => 0,
        (false, true) => 1,
        (false, false) => 2,
    }
}

fn pair(x: (C, C)) -> u8 {
    match x {
        (C.R, C.R) => 0,
        (C.R, C.G) => 1,
        (C.G, _) => 2,
    }
}

fn fields(p: P) -> u8 {
    match p {
        P { a: C.R, .. } => 0,
        P { a: C.G, b: true } => 1,
        P { a: C.G, b: false } => 2,
    }
}

fn nested(o: Option<(C, bool)>) -> u8 {
    match o {
        Some((C.R, _)) => 0,
        Some((C.G, b)) => if b { 1 } else { 2 },
        None => 3,
    }
}
