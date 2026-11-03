// mote: check
// The rest of a slice pattern borrows the array.
fn main() -> usize {
    var s: [u8; >..<] = []
    s.push(1)
    s.push(2)
    let n = match s {
        [a, ..rest] => {
            s.pop()
            // error@+1: 'rest' is used after local 's' was truncated on line 9
            rest.len()
        }
        _ => 0,
    }
    n
}
