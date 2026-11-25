// mote: check
// A project whose mote.toml says [target] host = "macos-aarch64": plain
// `mote test` of it builds its tests for that host and runs them natively
// (docs/tools.md §2.8; ../run.sh, on an Apple silicon Mac): a pass, and
// an overflow that traps at the line of the add.
fn sum(xs: &[u32]) -> u32 {
    var s: u32 = 0
    for x in xs { s = s + x }
    s
}

#[test]
fn sums() {
    let xs: [u32; 4] = [1, 2, 3, 4]
    assert(sum(&xs) == 10)
}

#[test]
fn overflows() {
    let xs: [u32; 2] = [0xFFFF_FFFF, 1]
    assert(sum(&xs) == 0)
}
