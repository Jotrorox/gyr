// mote: check
// The type checker refuses a uniform of a struct without the gpu layout (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

shader s {
    uniform frame: Plain // error@+0: a uniform binding takes a struct with the gpu layout, as in struct Plain gpu { … }; Plain has none
    compute run(id: u32) workgroup 64 {}
}

fn main() {}
