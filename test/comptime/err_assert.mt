// mote: check
// assert(c) under comptime (docs/tools.md §2.3): a true c is nothing, a
// false one stops the evaluation with an error at the assert.
fn checked(x: u8) -> u8 {
    assert(x < 10) // error@+0: assertion failed
    x
}

const A: u8 = comptime checked(3)
const B: u8 = comptime checked(30)
