// mote: check
// free on a Pool(T, N, gen) is a truncation point of the pool, as doc.pdf
// says of Pool.free() (docs/roots.md §5, docs/bytes.md §5.2): a reference
// into one of its slots may not be used after it, whatever slot it names.
// A link may: it carries the generation that says whether it went stale.
struct Node { key: i16 }
static pool: Pool(Node, 8, gen) = Pool.new()

fn main() -> i16 {
    let l = pool.push(Node { key: 1 })
    let m = pool.push(Node { key: 2 })
    let r = &mut pool[m]
    pool.free(l)
    pool[m].key = 3
    // error@+1: 'r' is used after static 'pool' was truncated on line 13
    r.key
}
