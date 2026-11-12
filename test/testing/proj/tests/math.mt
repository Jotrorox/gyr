// mote: test
// One file of proj/tests (dirs.mt runs the directory); alone it is a root
// of its own.
fn double(x: u16) -> u16 { 2 * x }

#[test]
fn doubles() {
    assert(double(21) == 42)
}
