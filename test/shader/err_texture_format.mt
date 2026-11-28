// mote: check
// The type checker refuses a texture format that does not exist (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    texture t: texture<rgba> // error@+0: a texture binding is texture<F>, F one of f32x4, u8x4, f32 or u32 (docs/shader.md §3.1)
    compute run(id: u32) workgroup 64 {}
}

fn main() {}
