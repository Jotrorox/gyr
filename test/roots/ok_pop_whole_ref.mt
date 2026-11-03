// mote: check
// A reference to the whole array survives a pop; only references into
// its elements are truncated.
fn main() -> usize {
    var s: [u8; >..<] = []
    let all = &mut s
    all.push(1)
    all.pop()
    all.push(2)
    all.len()
}
