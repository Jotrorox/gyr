// mote: check --roots
// The longest example (Goose README): the result is rooted at both
// arguments, so it lives as long as the shorter-lived one. Each distinct
// root pattern is one instance.
fn longest(a: &[u8], b: &[u8]) -> &[u8] {
    if a.len() >= b.len() { a } else { b }
}

fn main() -> usize {
    let x: [u8; 3] = [1, 2, 3]
    var r: &[u8] = &x
    {
        let y: [u8; 2] = [4, 5]
        let z = longest(&x, &y)
        let w = longest(&y, &y)
        r = longest(&x, &x)
    }
    r.len()
}
