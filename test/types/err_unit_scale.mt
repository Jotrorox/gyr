// mote: check
fn f(d: Duration) -> Duration {
    // error@+1: Duration is an opaque unit: only + and - with another Duration are allowed
    d * 2
}
