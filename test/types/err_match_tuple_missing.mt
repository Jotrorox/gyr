// mote: check
// The missing value is named.
fn both(t: (bool, bool)) -> u8 {
    // error@+1: match on (bool, bool) does not cover (false, false)
    match t {
        (true, _) => 0,
        (false, true) => 1,
    }
}
