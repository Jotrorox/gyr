// mote: check
// The type checker refuses a built-in input of the wrong type (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    compute run(id: i32) workgroup 64 {} // error@+0: stage input 'id' of a compute stage is u32, not i32
}

fn main() {}
