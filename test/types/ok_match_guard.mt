// mote: check
// A guarded arm can fail, so it covers nothing for the arms after it, and
// the same pattern again is reachable.
enum C { R, G }

fn f(c: C, x: u8) -> u8 {
    match c {
        C.R if x > 3 => 0,
        C.R => 1,
        C.G => 2,
    }
}
