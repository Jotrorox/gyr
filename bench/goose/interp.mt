// interp: build a random expression tree of the given depth (numbers,
// sums, products, negations) in one grow-only pool, children pushed
// before their parent, then evaluate it eight times modulo M, the pass
// index entering at the leaves. Ports Goose's interp.goose at commit
// 1838de45.
//
// Representation: Goose's nodes are a variable-mode enum (Expr..) in a
// global sequential array, linked by self-relative 4-byte references
// (Expr..&<u32>), a leaf 5 bytes and a binary node 9. Mote cannot follow
// that: a growing array cannot be a static (the pool is main's local,
// passed down by reference), a variable-mode payload holds bytes and no
// links, relative links are at most &<u16>, and a sequential array is
// iterated, not indexed, so a u32 byte offset into it could not be
// followed either. So the pool is an indexed array of the fixed mode
// (Expr, 12 bytes a node: the tag and two u32s) and a node holds the u32
// indices of its children; build returns the index of the node it pushed.
// Goose's case functions (one eval per variant, dispatched on the tag)
// are one eval with a match on the tag, which is the same jump.
use os.stdio
use std.fmt

const DEPTH: i64 = 24 // BENCH_N
const PASSES: i64 = 8
const M: i64 = 1000003 // Keeps every value in range: no overflow.

enum Expr {
    Num { v: i32 },
    Add { l: u32, r: u32 },
    Mul { l: u32, r: u32 },
    Neg { of: u32 },
}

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
fn build(pool: &mut [Expr; >..], depth: i64, seed: u64) -> u32 {
    let s = xs_next(seed)
    if depth == 0 {
        pool.push(Expr.Num { v: xs_mod(s, 1000) as i32 })
        return (pool.len() - 1) as u32
    }
    let k = xs_mod(s, 8)
    if k < 1 {
        let a = build(pool, depth - 1, s)
        pool.push(Expr.Neg { of: a })
        return (pool.len() - 1) as u32
    }
    let a = build(pool, depth - 1, s)
    let b = build(pool, depth - 1, xs_next(s))
    if k < 5 {
        pool.push(Expr.Add { l: a, r: b })
    } else {
        pool.push(Expr.Mul { l: a, r: b })
    }
    (pool.len() - 1) as u32
}

// Dispatched on the tag. The pass index enters at the leaves so the eight
// evaluations are eight different computations (Goose's note: a backend
// that sees eval is pure otherwise hoists the whole call out of the loop).
#[recursive(max_depth = 32)]
fn eval(pool: &[Expr; >..], e: u32, p: i64) -> i64 {
    match &pool[e] {
        Expr.Num { v } => (v as i64 + p) % M,
        Expr.Add { l, r } => (eval(pool, l, p) + eval(pool, r, p)) % M,
        Expr.Mul { l, r } => (eval(pool, l, p) * eval(pool, r, p)) % M,
        Expr.Neg { of } => (M - eval(pool, of, p)) % M,
    }
}

fn main() {
    var pool: [Expr; >..] = []
    let root = build(&mut pool, DEPTH, 12345)
    var total: i64 = 0
    for p in 0..PASSES { total = (total + eval(&pool, root, p)) % M }
    print_i64(pool.len() as i64)
    print_i64(total)
}
