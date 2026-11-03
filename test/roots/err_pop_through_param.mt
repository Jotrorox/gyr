// mote: check
// T1 through a parameter.
fn top_after_pop(s: &mut [u8; >..<]) -> u8 {
    let t = &s[0]
    s.pop()
    // error@+1: 't' is used after the target of parameter 's' was truncated on line 5
    t +% 1
}
