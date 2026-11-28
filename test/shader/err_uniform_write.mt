// mote: check --shaders
// The lane refuses writing a uniform (docs/shader.md §8).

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
        frame.k = 1.0 // error@+0: binding 'frame' is read-only in a lane (a uniform)
    }
}

fn main() {}
