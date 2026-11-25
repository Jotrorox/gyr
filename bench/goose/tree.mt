// tree: build a complete binary tree of the given depth in one grow-only
// pool, children pushed before their parent, then sum it eight times, the
// pass index folded into every node. Ports Goose's tree.goose at commit
// 1838de45.
//
// Representation: Goose's pool is a global growing array; a growing array
// cannot be a static in Mote, so the pool is main's local, passed down by
// reference. Goose links nodes by nullable self-relative 4-byte references
// (TNode&<u32>?); Mote's relative links are at most &<u16>, and the top
// nodes' children are millions of nodes away, so a node holds the u32
// indices of its children in the pool instead, NONE for a leaf's. The node
// is 12 bytes either way, and build returns the index of the node it
// pushed where Goose returns a reference to it.
use os.stdio
use std.fmt

const DEPTH: i64 = 24 // BENCH_N
const PASSES: i64 = 8
const NONE: u32 = 0xffffffff

struct TNode { v: i32, l: u32, r: u32 }

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: i64) -> i64 { (x % (k as u64)) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

#[recursive(max_depth = 32)]
fn build(pool: &mut [TNode; >..], depth: i64, seed: u64) -> u32 {
    if depth == 0 {
        pool.push(TNode { v: xs_mod(seed, 1000) as i32, l: NONE, r: NONE })
        return (pool.len() - 1) as u32
    }
    let l = build(pool, depth - 1, xs_next(seed))
    let r = build(pool, depth - 1, xs_next(seed + 1))
    pool.push(TNode { v: xs_mod(seed, 1000) as i32, l: l, r: r })
    (pool.len() - 1) as u32
}

// The pass index is folded into every node's contribution, so the eight
// passes are eight different computations (Goose's note: a backend that
// sees sum_tree is pure would otherwise hoist it out of the loop).
#[recursive(max_depth = 32)]
fn sum_tree(pool: &[TNode; >..], n: u32, p: i64) -> i64 {
    let node = &pool[n]
    var t: i64 = (node.v as i64) ^ p
    if node.l != NONE { t += sum_tree(pool, node.l, p) }
    if node.r != NONE { t += sum_tree(pool, node.r, p) }
    t
}

fn main() {
    var pool: [TNode; >..] = []
    let root = build(&mut pool, DEPTH, 12345)
    var total: i64 = 0
    for p in 0..PASSES { total += sum_tree(&pool, root, p) }
    print_i64(pool.len() as i64)
    print_i64(total)
}
