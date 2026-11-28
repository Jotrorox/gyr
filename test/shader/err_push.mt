// mote: check --shaders
// The lane refuses push grows an array at run time (docs/shader.md §8).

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
        var xs = [1, 2]
        xs.push(3) // error@+0: a lane has no data stack: 'push' grows or shrinks an array at run time; a lane-local array has a fixed length, [T; N]
    }
}

fn main() {}
