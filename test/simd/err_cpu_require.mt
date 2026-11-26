// mote: check --host linux-x86_64
// cpu.require names a feature of the target's arch (docs/simd.md §9);
// a feature is one of std.cpu's constants, named bare.
use std.cpu

fn main() {
    comptime cpu.require(avx2)
    // error@+1: cpu.require(neon): linux-x86_64 is x86-64; neon is an AArch64 feature
    comptime cpu.require(neon)
}
