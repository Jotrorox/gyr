// mote: check
// The type checker refuses a workgroup of no invocations (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    compute run(id: u32) workgroup 0 {} // error@+0: a workgroup has 1 to 1024 invocations, not 0
}

fn main() {}
