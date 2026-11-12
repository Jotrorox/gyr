// mote: timing --sim --target rp2040
// A counted loop that runs at least once and whose header is its test
// alone (docs/thumb.md §6.1) has the test at the bottom of its latch: the
// header has no code, and the loop record is one of a loop that tests at
// the bottom, so mote timing takes trips − 1 passes of its back edge
// (docs/stack.md §4) and both functions stay exact; `i = i + 1` of a u8
// below 10 needs no uxtb. rotate.run.sim and rotate_v8m.run.sim (the
// RP2350) check the cycles in the simulator (--profile). #[ram] keeps
// them calls, and exact without the XIP flash's misses.
static var table: [u8; 6] = [1, 2, 3, 4, 5, 6]
static var out: u32 = 0

#[ram]
fn summed() -> u32 {
    var s: u32 = 0
    for v in table { s = s +% v as u32 }
    s
}

#[ram]
fn counted() -> u32 {
    var s: u32 = 0
    var i: u8 = 0
    while i < 10 {
        s = s +% i as u32
        i = i + 1
    }
    s
}

fn main() {
    out = summed() +% counted()
}
