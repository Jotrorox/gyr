// mote: check --shaders
// The lane refuses barrier inside an if (docs/shader.md §8).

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
        if id > 3 {
            barrier() // error@+0: barrier is at the top of a compute stage's body, where every invocation reaches it
        }
    }
}

fn main() {}
