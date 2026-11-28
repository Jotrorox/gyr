// mote: check
// The type checker refuses a vertex stage that does not return Position (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    vertex corner(v: u32) -> simd<f32, 4> {} // error@+0: a vertex stage returns Position: its clip position and its @varyings (docs/shader.md §3.3)
}

fn main() {}
