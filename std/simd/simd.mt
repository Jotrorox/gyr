// std.simd: vectors of lanes (docs/simd.md). doc.pdf: "std.simd.Simd(f32,
// 8) is a comptime type function; arithmetic is elementwise, comparisons
// give a mask, and select, shuffle, reduce_add, load, store, gather lower
// to one instruction where the ISA has it and to a loop where it does not."
//
//     use std.simd
//     type Bytes = simd.Simd(u8, 16)
//
//     fn count(s: &[u8], c: u8) -> u64 {
//         var n: u64 = 0
//         var i: usize = 0
//         while i + 16 <= s.len() {
//             n += (Bytes.load(s, i) == c).count() as u64
//             i += 16
//         }
//         n
//     }
//
// The types are built in: simd<T, N> (T an integer, a q<I,F>, f32 or f64;
// N a power of two, at most 64 bytes in all) and mask<T, N>, what a
// comparison gives. Their operators, associated functions (V.splat,
// V.from, V.load, V.gather) and methods (lane, with_lane, store, to_array,
// min, max, reduce_*, sum, shuffle, dot_add; on a mask select, any, all,
// count, bits) are the compiler's (docs/simd.md §3). Which instructions
// they become is the stage simd's choice per instruction set (§5); `mote
// size --why FN` says what fell back to scalar code.

// simd<T, N>, written as doc.pdf writes it.
pub fn Simd(T: type, N: usize) -> type { simd<T, N> }

// mask<T, N>: what comparing two Simd(T, N) gives.
pub fn Mask(T: type, N: usize) -> type { mask<T, N> }
