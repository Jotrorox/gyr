// mote: check --shaders
// The lane refuses a static: host memory a lane cannot reach (docs/shader.md §8).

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
        items[id].n = COUNTER // error@+0: 'COUNTER' is not a binding, a stage input or a local of this shader: a lane cannot reach host memory (bind it as a uniform or storage buffer)
    }
}

fn main() {}
