// mote: check
// Pushing references to locals of the same block.
fn main() -> usize {
    var refs: [&u8; ..4] = []
    let x: u8 = 1
    let y: u8 = 2
    refs.push(&x)
    refs.push(&y)
    refs.len()
}
