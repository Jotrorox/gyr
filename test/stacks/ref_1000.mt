// mote: size --stacks
// A reference held across a thousand pushes (docs/stacks.md §7): memory
// on a data stack never moves, so 'first' and 'cell' stay valid while the
// array grows, and writes through them land in the array. A grow-only
// array has no truncation point, so root inference has nothing to say.
// 1000 bytes and the length: proven, within the 1 KiB region.
fn main() {
    var bytes: [u8; >..] = [7]
    let first = &bytes[0]
    let cell = &mut bytes[0]
    for i in 0..1000 {
        bytes.push(i as u8)
        cell = cell +% 1
    }
    assert(bytes.len() == 1001)
    assert(first == 7 +% 232)
    assert(bytes[0] == first)
    assert(bytes[1000] == 231)
}
