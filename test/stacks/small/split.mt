// mote: size --stacks
// The split (docs/stacks.md §5): a proven stack gets exactly its high-water
// mark, here 10 bytes, and the checked stacks share the rest of the 64
// bytes: one here, so 54. 'q' and 'other' share it: other is not pushed
// while drain's q is above it.
fn drain(n: u8) -> u8 {
    var q: [u8; >..<] = []
    var i: u8 = 0
    while i < n {
        q.push(i)
        i += 1
    }
    var s: u8 = 0
    while !q.is_empty() { s +%= q.pop().unwrap() }
    s
}

fn main() {
    var fixed: [u8; >..] = []
    for i in 0..8 { fixed.push(i) }
    var other: [u16; >..] = []
    var k: u8 = 0
    while k < 5 {
        other.push(k as u16)
        fixed[0] = drain(k)
        k += 1
    }
    assert(other.len() == 5)
    assert(fixed[0] == 6)
}
