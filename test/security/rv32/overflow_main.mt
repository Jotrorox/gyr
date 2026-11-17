// mote: sim --until 30ms
// The main stack's guard on rv32full (docs/security.md §10): dive's
// #[recursive(max_depth = 4)] is a lie, so mote stack's bound does not
// hold. There is no stack limit register: the stack runs down into the
// guard under it, as deep as two of the largest frame, and the first
// store a frame makes there is a store access fault (a locked PMP entry
// with no permission). __guard works the address out from the store at mepc (Hazard3's mtval reads 0), names the main stack's guard in
// the trap word and resets the part (RESET: the watchdog); the second boot
// finds the trap in the boot record and stops. The simulator says the
// stack went past mote stack's bound: the error that the guard turned
// from corruption into a reset.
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
