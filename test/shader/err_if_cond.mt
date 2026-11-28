// mote: check --shaders
// The lane refuses an if on a number (docs/shader.md §8).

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
        if items[id].n { // error@+0: an if takes a bool, not u32: compare it, as in x != 0
            return
        }
    }
}

fn main() {}
