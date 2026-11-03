// mote: check
enum C { R, G }
struct P { a: C, b: bool }

fn fields(p: P) -> u8 {
    // error@+1: match on P does not cover P { a: C.G, b: false }
    match p {
        P { a: C.R, .. } => 0,
        P { b: true, .. } => 1,
    }
}
