// mote: check --shaders
// The lane refuses f32 and u32 in one operation (docs/shader.md §8).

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
        items[id].v = items[id].v + items[id].n // error@+0: '+' takes two operands of one type (or a vector and its lane type): not f32 and u32
    }
}

fn main() {}
