// mote: check
// The type checker refuses an input a compute stage does not have (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    compute run(pixel: simd<f32, 4>) workgroup 64 {} // error@+0: 'pixel' is not an input of a compute stage; its inputs are id, local_id, workgroup_id
}

fn main() {}
