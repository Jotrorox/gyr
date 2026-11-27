// mote: check
// extend copies scalars as bytes: an element holding a reference has
// roots a push records, one by one (docs/stacks.md §8.1).
fn f(r: &u8) -> usize {
    var a: [&u8; >..] = []
    let s: [&u8; 1] = [r]
    // error@+1: extend copies elements of a scalar type, not &u8; push each element
    a.extend(&s)
    a.len()
}
