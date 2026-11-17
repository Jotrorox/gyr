// mote: test --target esp32c3
// The tests on the ESP32-C3's own machine (docs/tools.md §2, docs/sim_esp.md):
// each verdict is reported, a failed assertion and a trap among them, as
// on any part. Phase 3 task 60's tests ran on rv32noa while a failure on
// this machine ran out of cycles instead (fixed with task 56b).
#[test]
fn passes() {
    assert(1 + 1 == 2)
}

#[test]
fn fails() {
    assert(1 + 1 == 3) // error@+0: assertion failed in test fails
}

static var zero: u32 = 0

#[test]
fn divides() {
    let q = 100 / zero // error@+0: trap div_zero in test divides
    assert(q == 0)
}
