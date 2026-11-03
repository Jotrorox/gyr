// mote: check
fn f() {
    // error@+1: expected Frequency, found Duration
    let clock: Frequency = 500.ms()
}
