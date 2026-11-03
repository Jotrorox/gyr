// mote: check
fn f() -> Duration {
    // error@+1: cannot convert integer literal to Duration with 'as': units are opaque and made only by unit methods
    5 as Duration
}
