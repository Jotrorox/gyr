// mote: test
// The other file of proj/tests: one image holds the tests of both when the
// directory is given.
#[test]
fn counts() {
    var n: u8 = 0
    for _ in 0..10 {
        n = n + 1
    }
    assert(n == 10)
}
