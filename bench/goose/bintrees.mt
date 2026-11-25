// bintrees: the Benchmarks Game's binary-trees. Build a great many
// short-lived complete binary trees, check each, throw it away, with one
// long-lived tree kept across the run. Ports Goose's bintrees.goose at
// commit 1838de45.
//
// Each tree is a growing array local to the function that builds it, so
// the discard is the data stack's top going back at scope exit, as in
// Goose. Representation: Goose links nodes by 4-byte relative references
// (TNode&<u32>?); Mote's relative links are at most &<u16>, and a subtree
// of depth 16 is more than 65535 nodes away, so a node holds the u32
// indices of its children in the array instead, NONE for a leaf's absent
// child. The node is 8 bytes either way, and make returns the index of the
// node it pushed where Goose returns a reference to it.
use os.stdio
use std.fmt

const MAXDEPTH: i64 = 19 // BENCH_N
const MINDEPTH: i64 = 4
const NONE: u32 = 0xffffffff

struct TNode { l: u32, r: u32 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

#[recursive(max_depth = 32)]
fn make(pool: &mut [TNode; >..], depth: i64) -> u32 {
    if depth == 0 {
        pool.push(TNode { l: NONE, r: NONE })
        return (pool.len() - 1) as u32
    }
    let l = make(pool, depth - 1)
    let r = make(pool, depth - 1)
    pool.push(TNode { l: l, r: r })
    (pool.len() - 1) as u32
}

#[recursive(max_depth = 32)]
fn check(pool: &[TNode; >..], n: u32) -> i64 {
    let l = pool[n].l
    if l == NONE { return 1 }
    let r = pool[n].r
    if r == NONE { return 1 }
    1 + check(pool, l) + check(pool, r)
}

// Build, check, discard: the pool is a local, so the discard is free.
fn tree_check(depth: i64) -> i64 {
    var pool: [TNode; >..] = []
    let root = make(&mut pool, depth)
    check(&pool, root)
}

fn main() {
    print_i64(tree_check(MAXDEPTH + 1)) // The stretch tree.
    var long: [TNode; >..] = []
    let lroot = make(&mut long, MAXDEPTH)
    var d = MINDEPTH
    while d <= MAXDEPTH {
        let iters: i64 = 1 << (MAXDEPTH - d + MINDEPTH)
        var sum: i64 = 0
        for i in 0..iters { sum += tree_check(d) }
        print_i64(iters)
        print_i64(d)
        print_i64(sum)
        d += 2
    }
    print_i64(check(&long, lroot))
}
