// mote: check --shaders
// The lane refuses a stage calling itself: no recursion on a GPU (docs/shader.md §8).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }

const TABLE: u32 = 4
static COUNTER: u32 = 0

fn helper(x: f32) -> f32 { x }

shader s {
    uniform frame: Frame
    storage items: [Item]
    storage src: &[f32]

    compute run(id: u32) workgroup 64 {
        run(id + 1) // error@+0: 'run' is a stage: a lane cannot call a stage (no recursion on a GPU)
    }
}

fn main() {}
