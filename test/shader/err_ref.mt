// mote: check --shaders
// The lane refuses a reference: a lane cannot point into memory (docs/shader.md §8).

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
        let r = &items[id] // error@+0: a lane has no references: '&' would point into memory a lane cannot reach; pass values
    }
}

fn main() {}
