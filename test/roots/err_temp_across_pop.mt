// mote: check
// T3: an argument computed before a truncation in the same call.
fn use2(a: &u8, b: Option<u8>) -> u8 { a +% 0 }

fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    // error@+1: a reference into local 's' is still in use here after it was truncated
    use2(&s[0], s.pop())
}
