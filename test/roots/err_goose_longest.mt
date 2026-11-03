// mote: check
// The longest example's error: the result may be rooted at 'y', which
// ends before 'r'.
fn longest(a: &[u8], b: &[u8]) -> &[u8] {
    if a.len() >= b.len() { a } else { b }
}

fn main() -> usize {
    let x: [u8; 3] = [1, 2, 3]
    var r: &[u8] = &x
    {
        let y: [u8; 2] = [4, 5]
        // error@+1: cannot store a reference to local 'y' in local 'r', which outlives it
        r = longest(&x, &y)
    }
    r.len()
}
