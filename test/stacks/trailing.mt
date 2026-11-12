// mote: size --stacks
// A push inside a trailing block (docs/stacks.md §3.2): the block runs
// inside the function it is given to, as often as that one likes, so the
// count is unbounded, and the function's own arrays are above the
// caller's while it runs: 'each' keeps 'order', so 'got' is on another
// stack.
fn each(n: u8, f: fn(u8)) {
    var order: [u8; >..] = []
    for i in 0..4 { order.push(n - i) }
    for v in order { f(v) }
}

fn main() {
    var got: [u8; >..] = []
    each(10) { v => got.push(v) }
    assert(got.len() == 4)
    assert(got[3] == 7)
}
