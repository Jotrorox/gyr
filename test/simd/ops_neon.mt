// mote: size --host linux-aarch64
// test/simd/ops/ops.mt with NEON's table (docs/simd.md §5.4, §6): every
// operation of a native, split and scalar shape through the selection.
use ops

static var N: u32 = 3

fn main() {
    ops.all(N)
}
