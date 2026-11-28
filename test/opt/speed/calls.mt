// mote: ir --verify --after speed
// A call of a function that changes no length its caller can see
// (docs/passes.md §5.1, IRF_NOLENW): count reads the pool's length once,
// its second index's bounds check after the first call reading the same
// one (count pushes nothing; tally, which it calls, pushes only to an
// array of its own frame, a fresh view). grow, copied into main, pushes
// to the pool, so main reads its length again after it.
struct Node { l: u32, r: u32 }

static var K: u32 = 3

fn tally(d: u32) -> u32 {
    var t: [u32; >..] = []
    for i in 0..d { t.push(i) }
    t.len() as u32
}

#[recursive(max_depth = 8)]
fn count(pool: &[Node; >..], n: u32, d: u32) -> u32 {
    if d == 0 { return 1 }
    let a = count(pool, pool[n].l, d - 1)
    a +% count(pool, pool[n].r, d - 1) +% tally(d)
}

fn grow(pool: &mut [Node; >..]) {
    for i in 0..K { pool.push(Node { l: i, r: 0 }) }
}

fn main() -> u8 {
    var pool: [Node; >..] = []
    pool.push(Node { l: 0, r: 0 })
    let a = pool[0].l
    grow(&mut pool)
    let b = pool[1].r
    (count(&pool, 0, K) +% a +% b) as u8
}
