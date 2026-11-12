// mote: size --stacks
// The high-water mark through calls (docs/stacks.md §4): main's 'acc' is
// below each callee's array, and each call frees its array when it
// returns, so the stack needs main's array plus the deepest call: 'outer'
// with its 'mid' and inner's 'leaf' above it.
fn inner(k: u8) -> u8 {
    var leaf: [u8; >..] = []
    for i in 0..3 { leaf.push(k +% i) }
    leaf[2]
}

fn outer(k: u8) -> u8 {
    var mid: [u8; >..] = []
    for i in 0..2 { mid.push(inner(k +% i)) }
    mid[0] +% mid[1]
}

fn main() {
    var acc: [u8; >..] = []
    for i in 0..4 { acc.push(outer(i)) }
    assert(acc[0] == 5)
    assert(acc[3] == 11)
}
