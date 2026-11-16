// std.crypto.rng under `mote test` (docs/accel.md §9): xoshiro128** from
// the state 1, 2, 3, 4 gives 0x2D00 and then 0 (worked by hand from the
// algorithm: rotl(2 × 5, 7) × 9 = 11520, and the second state's s[1] is
// 0), and the program's generator's sequence is locked: unseeded (seed 0)
// and after seed(0x12345678). The locked values were computed from the
// published algorithm by a separate script (docs/accel.md §9), not read
// from this implementation.
use std.crypto.rng

#[test]
fn reference_state() {
    var g = rng.Soft { s: [1, 2, 3, 4] }
    assert(rng.step(&mut g) == 0x2D00)
    assert(rng.step(&mut g) == 0)
    assert(rng.step(&mut g) == 0x5A7080)
}

#[test]
fn seed_zero_state() {
    let g = rng.from_seed(0)
    assert(g.s[0] == 0 && g.s[1] == 0x92CA2F0E && g.s[2] == 0x3CD6E3F3 && g.s[3] == 0x1B147DCC)
}

#[test]
fn sequence_locked() {
    assert(rng.next().block() == 0xC522BEDE)
    assert(rng.next().block() == 0x88043E4B)
    assert(rng.next().block() == 0x09987196)
    assert(rng.next().block() == 0x6F124F5F)
}

#[test]
fn seeded_sequence_locked() {
    rng.seed(0x12345678)
    assert(rng.next().block() == 0x3E0FAAD6)
    assert(rng.next().block() == 0x580F99FF)
}

#[test]
fn through_the_trait() {
    var g = rng.from_seed(0)
    assert(g.next_u32().block() == 0xC522BEDE)
}
