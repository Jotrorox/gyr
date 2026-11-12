// mote: test --target atmega328p
// The tests run on the part the target names: the ATmega328P's image (call
// and jmp, a 2 KiB SRAM) keeps the same test block below its reserved
// bytes, and a trap is found by its address the same way.
#[test]
fn passes() {
    assert(1 + 1 == 2)
}

static var zero: u16 = 0

#[test]
fn divides() {
    let q = 100 / zero // error@+0: trap div_zero in test divides
    assert(q == 0)
}
