// mote: check
// Loops of a constant count copied out (docs/host.md §17, before step 0:
// pass_unroll) and a recursive function's own calls given its body once
// (docs/passes.md §9, step 1b), run natively by ../../run.sh. Each test
// computes through the copied code and compares with the same computation
// on a count or a depth that comes from a static (not copied out); the
// tests that end in `_traps` must trap where the loop or the call as
// written trapped.
static var U_THREE: u32 = 3
static var U_FOUR: usize = 4
static var U_BIG: i64 = 0x3fff_ffff_ffff_ffff

struct M3 { m: [f32; 9] }

// the three loops of a 3x3 product, all copied out
fn mul3(a: &M3, b: &M3, c: &mut M3) {
    for i in 0..3 {
        for j in 0..3 {
            var s: f32 = 0.0
            for k in 0..3 { s = s + a.m[i * 3 + k] * b.m[k * 3 + j] }
            c.m[i * 3 + j] = s
        }
    }
}

fn mul3_ref(a: &M3, b: &M3, c: &mut M3, n: u32) {
    for i in 0..n {
        for j in 0..n {
            var s: f32 = 0.0
            for k in 0..n { s = s + a.m[i * n + k] * b.m[k * n + j] }
            c.m[i * n + j] = s
        }
    }
}

#[test]
fn product_of_three() {
    var a = M3 { m: [0.0; 9] }
    var b = M3 { m: [0.0; 9] }
    for q in 0..9 {
        let x = q as f32
        let half: f32 = 0.5
        let two: f32 = 2.0
        a.m[q] = x * half - half
        b.m[q] = two - x * half * half
    }
    var c = M3 { m: [0.0; 9] }
    var d = M3 { m: [0.0; 9] }
    mul3(&a, &b, &mut c)
    mul3_ref(&a, &b, &mut d, U_THREE)
    for q in 0..9 { assert(c.m[q] == d.m[q]) }
}

// a counter that steps past its type's end: 250, 253, then 0, 3, ... (the
// copy-out needs the value after the last to stay in the type)
fn wrapping_steps() -> u32 {
    var n: u32 = 0
    var i: u8 = 250
    while i < 255 {
        n += 1
        i +%= 3
    }
    n
}

#[test]
fn counter_past_its_end() {
    assert(wrapping_steps() == 87)
}

// a step of 2 and a bound that is not on the steps; the counter read after
fn odd_sum() -> u64 {
    var t: u64 = 0
    var i: u64 = 1
    while i < 10 {
        t = t * 10 + i
        i += 2
    }
    t * 100 + i
}

#[test]
fn steps_of_two() {
    assert(odd_sum() == 1357911)
}

// a bounds check at an index the copy makes a constant: the fourth fails
fn sum4(a: &[u32]) -> u32 {
    var t: u32 = 0
    for i in 0..4 { t += a[i] }
    t
}

#[test]
fn copied_check_traps() {
    let a: [u32; 3] = [1, 2, 3]
    assert(sum4(&a[0..U_FOUR - 1]) == 6)
}

// a recursive function with two calls of itself: each gets its body once
#[recursive(max_depth = 16)]
fn tree_sum(depth: u32, v: i64) -> i64 {
    if depth == 0 { return v }
    v + tree_sum(depth - 1, v * 2) + tree_sum(depth - 1, v * 2 + 1)
}

fn tree_sum_ref(depth: u32, v: i64) -> i64 {
    var t: i64 = 0
    var lo = v
    var n: i64 = 1
    for _ in 0..depth + 1 {
        for k in 0..n { t += lo + k }
        lo = lo * 2
        n = n * 2
    }
    t
}

#[test]
fn recursion_once_more() {
    for d in 0..12 { assert(tree_sum(d, 1) == tree_sum_ref(d, 1)) }
}

// the copy's overflow check traps where the call's did, at the same line
#[test]
fn recursion_traps() {
    assert(tree_sum(3, U_BIG) == 0)
}

// a remainder and a quotient by one constant, one division (pass_divrem):
// negative values too, against the same by a divisor from a static
static var TEN: i64 = 10

fn digit_sum(v: i64) -> i64 {
    var d = v
    var t: i64 = 0
    while d != 0 {
        t = t * 3 + d % 10
        d /= 10
    }
    t
}

fn digit_sum_ref(v: i64) -> i64 {
    var d = v
    var t: i64 = 0
    while d != 0 {
        t = t * 3 + d % TEN
        d /= TEN
    }
    t
}

#[test]
fn division_once() {
    var x: i64 = -100000
    while x < 100000 {
        assert(digit_sum(x) == digit_sum_ref(x))
        x += 997
    }
    assert(digit_sum(-9223372036854775807) == digit_sum_ref(-9223372036854775807))
}
