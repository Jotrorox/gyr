// mote: ir --after reach --target attiny85 --verify
// std.test's built-ins (docs/ir.md §4, docs/tools.md §2.2) as mote test's
// harness uses them: test_case reads the selected test, test_verdict
// writes the verdict; and assert, whose false condition traps with reason
// assert at the call (docs/tools.md §2.3). A library: the built-ins reach
// the test block, which only an image mote test builds has.
use std.test

fn check(x: u8) { assert(x == 3) }

pub fn harness() {
    match test.begin() {
        0 => check(3),
        _ => {}
    }
    test.pass()
}
