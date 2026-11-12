// mote: timing counted --sim
// mote timing FN on the RP2040 (docs/stack.md §4, §10): counted's line,
// then its blocks, its loop with its trip count, and the XIP lines it can
// miss (what a run from flash adds to the cycles as from SRAM).
static var out: u32 = 0

fn counted() -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < 10 {
        s = s +% i
        i = i +% 1
    }
    s
}

fn main() {
    out = counted()
}
