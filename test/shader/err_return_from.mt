// mote: check --shaders
// The lane refuses return ... from (docs/shader.md §8).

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
        return 1 from run // error@+0: a lane has no 'return ... from': it returns from its stage only
    }
}

fn main() {}
