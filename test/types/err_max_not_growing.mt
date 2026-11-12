// mote: check
// max = N bounds growing arrays only: a [T; ..N] states its capacity in
// its type (docs/stacks.md §2).
fn f() -> usize {
    // error@+1: 'max =' bounds a growing array ([T; >..] or [T; >..<]), not [u8; ..8]
    var a: [u8; ..8] = [] max = 8
    a.len()
}
