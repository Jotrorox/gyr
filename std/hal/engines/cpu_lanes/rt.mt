// hal.engines.cpu_lanes: what the generated kernels call (docs/shader.md
// §12): the masks of the running lanes as each lane type's mask, and
// whether any lane runs. A lane's bool is a mask's bits, all ones or zero,
// in a simd<u32, LANES>.

// Does any lane of m run?
pub fn any(m: simd<u32, 4>) -> bool {
    (m != simd<u32, 4>.splat(0)).any()
}

// m's bits as the mask a simd<u32, 4> selects with.
pub fn mask_u(m: simd<u32, 4>) -> mask<u32, 4> {
    m != simd<u32, 4>.splat(0)
}

// m's bits as the mask a simd<i32, 4> selects with.
pub fn mask_i(m: simd<u32, 4>) -> mask<i32, 4> {
    let v = simd<i32, 4>.from([
        if m.lane(0) != 0 { 1 } else { 0 },
        if m.lane(1) != 0 { 1 } else { 0 },
        if m.lane(2) != 0 { 1 } else { 0 },
        if m.lane(3) != 0 { 1 } else { 0 },
    ])
    v != simd<i32, 4>.splat(0)
}
