// mote: check
fn f(d: Duration) -> Duration {
    // error@+1: expected Duration, found integer literal; say what the number is, as in 500.ms()
    d + 5
}
