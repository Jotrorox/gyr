// mote: size --host linux-x86_64
// test/simd/ops/ops.mt with SSE2's table (docs/simd.md §5.4, §7): a 32-byte
// vector two XMM registers, many operations the scalar fallback.
use ops

static var N: u32 = 3

fn main() {
    ops.all(N)
}
