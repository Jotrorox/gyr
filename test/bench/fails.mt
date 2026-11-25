// mote: check --host macos-aarch64
// A bench whose run traps, and one that hangs, fail with mote test's words
// (docs/tools.md §2.9, §2.8): the trap at its place, the hang at --until.
// run.sh runs them with --until 1s.
fn hang(n: u32) -> u32 {
    var i = n
    while i != 0 { i = i | 1 }
    i
}

#[bench]
fn fine() {}

#[bench]
fn traps() {
    let x: u32 = 0
    assert(x == 1)
}

#[bench]
fn hangs() {
    assert(hang(3) == 0)
}
