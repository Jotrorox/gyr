// mote: check
// The type checker refuses a storage binding with a length (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    storage items: [Item; 4] // error@+0: a storage binding is an array without a length, as in [Particle] (or &[Particle], read-only): its length is the bound buffer's
    compute run(id: u32) workgroup 64 {}
}

fn main() {}
