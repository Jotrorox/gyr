// scene: a scene graph, a tree of nodes with a local transform each and a
// variable number of children, built once; then for FRAMES frames a
// seventh of the nodes move and every world transform is recomputed top
// down, and the world translations are summed. Ports Goose's scene.goose
// at commit 1838de45.
//
// Every transform is an axis-aligned 90-degree rotation with an integer
// translation, so the float math is exact and the checksum bit-identical.
//
// Representation: Goose's pool is a static growing array; a growing array
// cannot be a static in Mote, so it is a local of main passed down by
// reference. Goose's node holds its children inline as a limited array of
// 4-byte relative references, (SNode&<u32>)[..MAXKIDS]; Mote's relative
// links are at most &<u16>, too short for this pool, so a node holds the
// u32 indices of its children in a [u32; ..MAXKIDS], and build returns
// the index of the node it pushed where Goose returns a reference to it.
// Goose's float3 (vec.goose's vec3<f32>) is a struct of three f32. Goose
// marks compose and update checkfree; Mote has no such attribute.
use os.stdio
use std.fmt

const DEPTH: i64 = 16 // BENCH_N
const FRAMES: i64 = 16
const MAXKIDS: i64 = 4

struct Float3 { x: f32, y: f32, z: f32 }

struct Xf { m: [f32; 9], t: Float3 }

struct SNode { id: i32, local: Xf, world: Xf, kids: [u32; ..4] }

static IDENT: Xf = Xf {
    m: [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
    t: Float3 { x: 0.0, y: 0.0, z: 0.0 },
}

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

// One of twelve axis-aligned rotations, from the seed.
fn rotation(seed: u64) -> [f32; 9] {
    let axis = xs_mod(seed, 3)
    let quarter = xs_mod(seed >> 8, 4)
    let zero: f32 = 0.0
    var c: f32 = 1.0
    var s: f32 = 0.0
    if quarter == 1 {
        c = 0.0
        s = 1.0
    } else if quarter == 2 {
        c = -1.0
        s = 0.0
    } else if quarter == 3 {
        c = 0.0
        s = -1.0
    }
    if axis == 0 { return [1.0, 0.0, 0.0, 0.0, c, zero - s, 0.0, s, c] }
    if axis == 1 { return [c, 0.0, s, 0.0, 1.0, 0.0, zero - s, 0.0, c] }
    [c, zero - s, 0.0, s, c, 0.0, 0.0, 0.0, 1.0]
}

// The node is pushed before its children, and each child's index is added
// to its parent's list as the child is built.
#[recursive(max_depth = 32)]
fn build(pool: &mut [SNode; >..], depth: i64, seed: u64) -> u32 {
    let r = xs_next(seed)
    let nd = pool.len() as u32
    pool.push(SNode {
        id: nd as i32,
        local: Xf {
            m: rotation(r),
            t: Float3 {
                x: xs_mod(r >> 16, 9) as f32,
                y: xs_mod(r >> 24, 9) as f32,
                z: xs_mod(r >> 32, 9) as f32,
            },
        },
        world: IDENT,
        kids: [],
    })
    if depth == 0 { return nd }
    let n = 1 + xs_mod(r >> 40, MAXKIDS as u64)
    for i in 0..n {
        let c = build(pool, depth - 1, xs_next(r +% i as u64))
        pool[nd].kids.push(c)
    }
    nd
}

// world = parent ∘ local: a 3x3 product and a transformed translation.
fn compose(p: &Xf, l: &Xf, w: &mut Xf) {
    for i in 0..3 {
        for j in 0..3 {
            var s: f32 = 0.0
            for k in 0..3 { s = s + p.m[i * 3 + k] * l.m[k * 3 + j] }
            w.m[i * 3 + j] = s
        }
    }
    w.t.x = p.m[0] * l.t.x + p.m[1] * l.t.y + p.m[2] * l.t.z + p.t.x
    w.t.y = p.m[3] * l.t.x + p.m[4] * l.t.y + p.m[5] * l.t.z + p.t.y
    w.t.z = p.m[6] * l.t.x + p.m[7] * l.t.y + p.m[8] * l.t.z + p.t.z
}

#[recursive(max_depth = 32)]
fn update(pool: &mut [SNode; >..], n: u32, parent: &Xf) {
    compose(parent, &pool[n].local, &mut pool[n].world)
    for k in pool[n].kids { update(pool, k, &pool[n].world) }
}

fn main() {
    var pool: [SNode; >..] = []
    let root = build(&mut pool, DEPTH, 12345)
    var total: i64 = 0
    for f in 0..FRAMES {
        // A seventh of the nodes move each frame: the animation.
        let step = (f % 5) as f32
        let eight: f32 = 8.0
        for i in 0..pool.len() {
            if pool[i].id as i64 % 7 == f % 7 {
                pool[i].local.t.x = step
                pool[i].local.t.z = eight - step
            }
        }
        update(&mut pool, root, &IDENT)
        // Where everything ended up, as an integer: exact in f32, summed in i64.
        for n in &pool { total += (n.world.t.x + n.world.t.y + n.world.t.z) as i64 }
    }
    print_i64(pool.len() as i64)
    print_i64(total)
}
