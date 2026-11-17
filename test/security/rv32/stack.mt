// mote: stack
// mote stack with guards on rv32full (docs/security.md §10, docs/stack.md
// §10.5): the main stack ends at its limit, the end of the guard under it,
// and the line says so. The guard is two of the largest frame deep (a
// power of two of at least the granule) since the PMP has no stack limit
// register; __pmp is a leaf called by the startup, __guard the trap
// vector, counted as the exceptions' entry.
static var depth: u32 = 0
static var seen: u32 = 0

#[recursive(max_depth = 3)]
fn climb(k: u32) -> u32 {
    if k == 0 { 0 } else { climb(k - 1) +% 1 }
}

fn main() -> never {
    depth = climb(2)
    loop {
        seen +%= 1
    }
}
