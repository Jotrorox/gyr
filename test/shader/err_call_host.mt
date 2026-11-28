// mote: check --shaders
// The lane refuses a call of a host function (docs/shader.md §8).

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
        items[id].v = helper(1.0) // error@+0: 'helper' is not an intrinsic: a lane calls only the intrinsics (dot, cross, normalize, length, mix, sin, cos, sqrt, abs, floor, min, max, clamp, sample, atomic_add, barrier, subgroup_sum), not host functions
    }
}

fn main() {}
