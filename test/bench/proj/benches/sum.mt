// mote: check
// The bench directory of test/bench/proj: its .mt files are one root, one
// image (docs/tools.md §2.9).
fn sum(n: u32) -> u32 {
    var s: u32 = 0
    for i in 0..n { s +%= i }
    s
}

#[bench]
fn sums() {
    assert(sum(1000) == 499500)
}
