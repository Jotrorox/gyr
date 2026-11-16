// mote: stack
// mote stack with guards (docs/security.md §5, docs/stack.md §10.5): each
// core's stack ends at its limit, the end of the guard under it: core 0's
// at the guard above core 1's top, core 1's at the guard above the
// statics, and the lines say so. overflow_core1.mt is the same layout
// with a bound that lies.
use hal.cpu

static var depth: u32 = 0
static var seen: u32 = 0

#[recursive(max_depth = 3)]
fn climb(k: u32) -> u32 {
    if k == 0 { 0 } else { climb(k - 1) +% 1 }
}

core 1 {
    depth = climb(2)
    loop { cpu.wfe() }
}

fn main() -> never {
    loop {
        seen +%= 1
    }
}
