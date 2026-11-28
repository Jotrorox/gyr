// mote: check --layout --target attiny85
// The gpu layout (docs/shader.md §3.2): std430 offsets, the same on every
// target and on the GPU: a vec2 aligned 8, a vec4 16, an array's stride its
// element's size rounded up to its alignment, a nested gpu struct at its
// own alignment, a q<8,8> 2 bytes; the struct's size rounded up to its
// largest field's alignment. On an AVR target, whose own alignment is 1,
// the offsets are the same.

struct Inner gpu { a: f32, b: simd<f32, 2> }
struct Outer gpu {
    flag: u32,
    v4: simd<f32, 4>,
    inner: Inner,
    arr: [simd<f32, 2>; 3],
    m: [simd<f32, 4>; 4],
    q: q<8, 8>,
    qs: simd<q<8, 8>, 2>,
    last: i32,
}

fn main() -> never {
    loop {}
}
