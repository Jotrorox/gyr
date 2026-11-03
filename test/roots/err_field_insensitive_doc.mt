// mote: check
// Documented conservatism (docs/roots.md §8): truncating one shrinkable
// array of a root ends interior references into another one.
struct Two { a: [u8; >..<], b: [u8; >..<] }

fn main() -> u8 {
    var t = Two { a: [], b: [] }
    t.a.push(1)
    t.b.push(2)
    let r = &t.a[0]
    t.b.pop()
    // error@+1: 'r' is used after local 't' was truncated on line 11
    r +% 0
}
