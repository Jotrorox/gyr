// mote: size --host linux-x86_64
// test/simd/ops/ops.mt with AVX2's table, the whole build assuming it
// (cpu.require, docs/simd.md §9): 32-byte vectors in YMM registers, the
// 16-byte ones SSE4.2's, and _start checking the CPU.
use ops
use std.cpu

static var N: u32 = 3

fn main() {
    comptime cpu.require(avx2)
    ops.all(N)
}
