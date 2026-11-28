// mote: check --shaders
// The lane refuses while: an unbounded loop (docs/shader.md §8).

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
        while items[id].v > 0.0 { // error@+0: a lane has no unbounded loops: 'while' may never end; write a bounded for i in a..b
            items[id].v -= 1.0
        }
    }
}

fn main() {}
