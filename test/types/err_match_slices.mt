// mote: check
fn f(xs: &[u8]) -> u8 {
    // error@+1: match on [u8] does not cover every length; add a '_' arm
    match xs {
        [] => 0,
        [a] => a,
    }
}
