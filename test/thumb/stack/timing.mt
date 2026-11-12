// mote: timing --sim
// mote timing on the RP2040 (docs/stack.md §4, §10): the cycles of the
// Cortex-M0+ (one per ALU instruction, two per load and store and taken
// branch, three per bl), as from SRAM; straight-line code and counted
// loops are exact, a branch whose two sides cost differently is
// data-dependent, a loop with a trip count computed at run time is
// unbounded, and so is its caller. The header says what XIP flash adds.
// timing.run.sim runs it with --profile: every exact function takes
// exactly these cycles, as from SRAM.
static var x: u32 = 5
static var y: u32 = 9
static var out: u32 = 0
static var table: [u8; 6] = [1, 2, 3, 4, 5, 6]

fn straight(a: u32, b: u32) -> u32 { (a +% b) ^ 0x5A }

fn counted() -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < 10 {
        s = s +% i
        i = i +% 1
    }
    s
}

fn summed() -> u32 {
    var s: u32 = 0
    for v in table { s = s +% v as u32 }
    s
}

fn pick(a: u32) -> u32 {
    if a > 3 { (a +% 7) ^ (a >> 1) } else { a }
}

fn spin(n: u32) -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < n {
        s = s +% 3
        i = i +% 1
    }
    s
}

fn twice(n: u32) -> u32 { spin(n) +% spin(1) }

fn main() {
    var r = straight(x, y)
    r = r +% counted() +% summed()
    r = r +% pick(x) +% pick(1) +% twice(y)
    out = r
}
