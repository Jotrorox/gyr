// mote: check
// S1: push stores its argument into the array.
fn main() -> usize {
    let x: u8 = 1
    var refs: [&u8; ..4] = []
    refs.push(&x)
    {
        let y: u8 = 2
        // error@+1: cannot store a reference to local 'y' in local 'refs', which outlives it
        refs.push(&y)
    }
    refs.len()
}
