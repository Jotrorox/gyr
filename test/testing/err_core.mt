// mote: test --target rp2040
// mote test runs one program, core 0's (docs/cores.md §9): a core block
// in a test file is refused.

// error@+1: mote test runs one program, core 0's: a test file has no core block (test a core's functions from a #[test] fn; docs/cores.md §9)
core 1 {
    loop {}
}

fn add(a: u32, b: u32) -> u32 { a + b }

#[test]
fn adds() {
    assert(add(2, 3) == 5)
}
