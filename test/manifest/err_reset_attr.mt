// mote: check
// #[reset(V)] misused (docs/manifest.md §15), reported by the resolver.

// error@+1: #[reset] gives a register's value at reset: #[reset(V)]
#[reset]
reg A @0x50 : u8

// error@+1: #[reset] belongs on a reg declaration
#[reset(1)]
const B: u8 = 1
