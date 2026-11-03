// mote: check
fn delay(d: Duration) {}
fn f() {
    // error@+1: expected Duration, found integer literal; say what the number is, as in 500.ms()
    delay(500)
}
