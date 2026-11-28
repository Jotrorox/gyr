// mote: check
// opt = "speed" on an AArch64 host, round 4 (docs/host.md §17): a data
// stack's top computed from the length where a push loop leaves
// (pass_topexit), a push's top and length stored once in a block when the
// next push stores them again (pass_memfwd), a push loop's length kept in
// a register though it writes fields. Each test pushes, then calls
// `stacked4`, whose own array goes on the same data stack above the
// caller's: a top left too low would put it over the caller's elements,
// which the test then sums. The counts come from statics, so that no
// constant folds them away.
static var R4: u32 = 1
static var NONE4: u32 = 0

struct Twin4 { a: u32, b: u32 }

// 7 × n pushed above whatever its caller has, and summed
fn stacked4(n: u32) -> u32 {
    var t: [u32; >..] = []
    for k in 0..n { t.push(7) }
    var s: u32 = 0
    for v in t { s +%= v }
    s
}

fn summed4(xs: &[u32; >..]) -> u32 {
    var s: u32 = 0
    for v in xs { s +%= v }
    s
}

#[test]
fn top_after_push_loop() {
    var xs: [u32; >..] = []
    for k in 0..(R4 * 100) { xs.push(k) }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 100 && summed4(&xs) == 4950)
}

#[test]
fn top_after_no_iteration() {
    var xs: [u32; >..] = [1, 2, 3]
    for k in 0..(NONE4 * 100) { xs.push(k) }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 3 && summed4(&xs) == 6)
}

#[test]
fn top_after_every_path() {
    var xs: [u32; >..] = []
    for k in 0..(R4 * 60) {
        if k % 3 == 0 {
            xs.push(k)
        } else {
            xs.push(k)
            xs.push(1)
        }
    }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 100 && summed4(&xs) == 1770 + 40)
}

#[test]
fn top_after_some_paths() {
    var xs: [u32; >..] = []
    for k in 0..(R4 * 60) {
        if k % 3 == 0 { xs.push(k) }
    }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 20 && summed4(&xs) == 570)
}

#[test]
fn top_after_break() {
    var xs: [u32; >..] = []
    for k in 0..(R4 * 100) {
        if k == R4 * 40 { break }
        xs.push(k)
    }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 40 && summed4(&xs) == 780)
}

#[test]
fn top_after_nested_loops() {
    var xs: [u32; >..] = []
    for i in 0..(R4 * 10) {
        for j in 0..i { xs.push(j) }
        xs.push(1000)
    }
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 55 && summed4(&xs) == 120 + 10000)
}

#[test]
fn top_after_extend_loop() {
    var bs: [u8; >..] = []
    for k in 0..(R4 * 50) {
        bs.extend(b"ab")
        bs.push(b'0' + (k % 10) as u8)
    }
    assert(stacked4(R4 * 300) == 2100)
    var s: u32 = 0
    for b in bs { s += b as u32 }
    assert(bs.len() == 150 && s == 50 * (97 + 98) + 50 * 48 + 5 * 45)
}

#[test]
fn top_after_records() {
    var ps: [Twin4; >..] = []
    for k in 0..(R4 * 64) { ps.push(Twin4 { a: k, b: k % 7 }) }
    assert(stacked4(R4 * 300) == 2100)
    var s: u32 = 0
    for p in ps { s += p.a + p.b }
    assert(ps.len() == 64 && s == 2016 + 9 * 21)
}

#[test]
fn pushes_in_one_block() {
    var xs: [u32; >..] = []
    for k in 0..NONE4 { xs.push(k) }
    xs.push(R4)
    xs.push(R4 * 2)
    xs.push(R4 * 3)
    assert(stacked4(R4 * 300) == 2100)
    xs.push(R4 * 4)
    xs.push(R4 * 5)
    assert(stacked4(R4 * 300) == 2100)
    assert(xs.len() == 5 && summed4(&xs) == 15)
}

#[test]
fn top_after_pop() {
    var xs: [u32; >..<] = []
    for k in 0..(R4 * 10) { xs.push(k) }
    xs.pop()
    xs.pop()
    for k in 0..(NONE4 * 10) { xs.push(k) }
    assert(stacked4(R4 * 300) == 2100)
    var s: u32 = 0
    for v in xs { s += v }
    assert(xs.len() == 8 && s == 28)
}

// a count down from a length keeps no check (docs/passes.md §5), from one
// more than it keeps the one that fails
fn down4(n: u32, extra: usize) -> u32 {
    var xs: [u32; ..32] = []
    for k in 0..n { xs.push(k + 1).unwrap() }
    var s: u32 = 0
    var i = xs.len() + extra
    while i > 0 {
        i -= 1
        s += xs[i]
    }
    s
}

#[test]
fn count_down() { assert(down4(R4 * 10, 0) == 55) }

#[test]
fn count_down_traps() { assert(down4(R4 * 10, R4 as usize) == 55) }
