// mote: check --host macos-aarch64
// The shapes simd<T, N> refuses (docs/simd.md §2.1): a lane type that is
// no number, N no power of two, more than 64 bytes.

// error@+1: simd<T, N> takes a lane type that is an integer, a q<I,F>, f32 or f64, not bool
type B = simd<bool, 4>
// error@+1: simd<T, N> takes N lanes, a power of two from 2 to 64, and at most 64 bytes in all; simd<u8, 3> is 3
type C = simd<u8, 3>
// error@+1: simd<T, N> takes N lanes, a power of two from 2 to 64, and at most 64 bytes in all; simd<u64, 16> is 128
type D = simd<u64, 16>

fn main() {}
