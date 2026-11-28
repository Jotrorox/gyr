// mote: check --shaders
// The lane refuses a for over something other than a range (docs/shader.md §8).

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
        for x in items { // error@+0: a lane's for runs over a range a..b of integers
            items[id].v = 1.0
        }
    }
}

fn main() {}
