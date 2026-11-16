// mote: sim --until 40ms
// Core 1's guard (docs/security.md §8): each core has a guard under its
// stack and its own MSPLIM (stack.mt: mote stack's lines end at them).
// Core 1's climb's #[recursive(max_depth = 3)] is a lie, its stack runs
// down to the guard above the statics, the push past MSPLIM is a stack
// overflow, and __guard (core 1's HardFault: the cores share the vector
// table) writes the trap word at the top of core 0's stack naming core
// 1's guard and resets; the second boot finds the trap and both cores
// stay. (A faulting program has a sim directive: the corpora,
// test/sim_corpus.sh and test/thumb_corpus.sh, run every check, size and
// stack case and fail on a fault.)
use hal.cpu

static var depth: u32 = 0
static var seen: u32 = 0

#[recursive(max_depth = 3)]
fn climb(k: u32) -> u32 {
    if k == 0 { 0 } else { climb(k - 1) +% 1 }
}

core 1 {
    if cpu.boot() & 0x8000 == 0 {
        depth = climb(1_000_000)
    }
    loop {}
}

fn main() -> never {
    loop {
        seen +%= 1
    }
}
