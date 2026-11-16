// mote: sim --until 30ms
// The main stack's guard (docs/security.md §8): dive's
// #[recursive(max_depth = 4)] is a lie, so mote stack's bound (the
// analysis exact, but of a recursion that goes deeper than it was told)
// does not hold. The stack runs down to its limit, the guard's end, where
// the push that would cross it is a stack overflow (MSPLIM): the fault
// enters __guard, which names the region in the trap word, and the part
// resets. The second boot finds the trap in the boot record and stops.
// The simulator says the stack went past mote stack's bound: the error
// that the guard turned from corruption into a reset.
use hal.cpu

static var depth: u32 = 0

#[recursive(max_depth = 4)]
fn dive(k: u32) -> u32 {
    depth = k
    if k == 0 { 0 } else { dive(k - 1) +% 1 }
}

fn main() -> never {
    if cpu.boot() & 0x8000 == 0 {
        depth = dive(1_000_000)
    }
    loop {}
}
