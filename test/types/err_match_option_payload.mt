// mote: check
// The missing value inside a payload is named, not just Some(_).
enum S { U, D }

fn f(o: Option<S>) -> u8 {
    // error@+1: match on Option<S> does not cover Some(S.D)
    match o {
        Some(S.U) => 0,
        None => 1,
    }
}
