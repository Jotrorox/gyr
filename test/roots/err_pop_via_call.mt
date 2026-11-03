// mote: check
// A call that pops its argument is a truncation point of the argument's root.
fn shrink(a: &mut [u8; >..<]) { a.pop() }

fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    let r = &s[0]
    shrink(&mut s)
    // error@+1: 'r' is used after local 's' was truncated on line 9
    r +% 0
}
