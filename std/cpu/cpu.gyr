// std.cpu: what the host's CPU has (docs/simd.md §9). doc.pdf: "CPU
// features are facts, comptime cpu.require(avx2) for a build that assumes
// the machine, #[dispatch(avx2, sse2)] for a function compiled per feature
// set and resolved once at first call."
//
//     use std.cpu
//     comptime cpu.require(avx2)       // every function compiled with AVX2;
//                                      // _start refuses a CPU without it
//     if cpu.has(dotprod) { … }        // in a #[dispatch] body: its feature
//
// A feature is named bare, one of the constants below; each belongs to an
// arch (§5.1). cpu.require of another arch's feature, or on a part, is
// refused. cpu.has is known per function when it is lowered: in a
// #[dispatch] body it says whether the body is the feature's.

// The build assumes the CPU has feature f (§9).
#[comptime]
#[intrinsic]
pub fn require(f: Str)

// Whether the function's instruction set has feature f (§9).
#[intrinsic]
pub fn has(f: Str) -> bool

// x86-64
pub const sse2: Str = "sse2"
pub const sse42: Str = "sse42"
pub const avx2: Str = "avx2"

// AArch64
pub const neon: Str = "neon"
pub const dotprod: Str = "dotprod"
pub const crc32: Str = "crc32"
pub const aes: Str = "aes"
pub const sha2: Str = "sha2"
