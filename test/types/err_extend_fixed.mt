// mote: check
// extend appends: an array of fixed length has no room for it (docs/
// stacks.md §8.1).
fn f() -> usize {
    var a: [u8; 4] = [0; 4]
    // error@+1: cannot extend [u8; 4]: the length of [u8; 4] is fixed
    a.extend(b"ab")
    a.len()
}
