// mote: check
// Generic structs take their arguments from the type or the context.
struct Pair<T> { a: T, b: T }
fn first(p: Pair<u8>) -> u8 { p.a }
fn f() -> u8 {
    let p: Pair<u8> = Pair { a: 1, b: 2 }
    let q: Pair<u16> = Pair { a: 3, b: 4 }
    first(p) +% q.b as u8
}
