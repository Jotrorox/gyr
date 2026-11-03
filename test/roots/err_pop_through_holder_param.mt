// mote: check
// A reference stored behind a parameter, then its array popped.
struct Holder { r: &u8, n: u8 }

fn f(h: &mut Holder, a: &mut [u8; >..<]) -> u8 {
    h.r = &a[0]
    a.pop()
    // error@+1: a reference held by the target of parameter 'h' is used after the target of parameter 'a' was truncated on line 7
    let x = h.r
    0
}
