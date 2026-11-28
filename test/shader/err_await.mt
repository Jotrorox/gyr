// mote: check --shaders
// The lane refuses await: a lane does not wait (docs/shader.md §8).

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
        let v = await items[id].v // error@+0: a lane cannot await: a GPU invocation runs to its end without waiting
    }
}

fn main() {}
