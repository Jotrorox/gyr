// mote: check
// What a `return … from` carries outlives every frame it leaves, so it
// holds no reference.
fn step(xs: &[u8]) -> u8 {
    // error@+1: 'return ... from first' cannot carry &[u8], which holds a reference: it outlives every frame it leaves
    if xs.len() > 3 { return xs from first }
    0
}
fn first(xs: &[u8]) -> &[u8] {
    let n = step(xs)
    xs
}
