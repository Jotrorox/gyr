// mote: check
// ?&T is an optional reference; None needs no null.
fn find(xs: &[u8], v: u8) -> ?&u8 {
    for i in 0..xs.len {
        if xs[i] == v { return Some(&xs[i]) }
    }
    None
}
