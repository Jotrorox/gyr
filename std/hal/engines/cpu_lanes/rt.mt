// hal.engines.cpu_lanes: what the generated kernels call (docs/shader.md
// §12): whether any lane runs. A lane's bool is a mask's bits, all ones or
// zero, in a simd<u32, LANES>; the kernels build the mask of a lane type
// where they select (a function returns no vector, docs/simd.md §4.3).

// Does any lane of m run?
pub fn any(m: simd<u32, 4>) -> bool {
    (m != simd<u32, 4>.splat(0)).any()
}
