// mote: check
// The type checker refuses two push blocks (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    push a: Frame
    push b: Frame // error@+0: a shader has one push block, 'a' (push constants are one range)
    compute run(id: u32) workgroup 64 {}
}

fn main() {}
