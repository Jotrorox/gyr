// mote: size --traps
// The plain form of a dereference through a stale link traps (docs/bytes.md
// §5.2): slot 1 is pushed, its link kept in `a`, the slot freed (its
// generation goes from 1 to 2) and pushed again (the pool has one slot,
// so push reuses it, of generation 3), and then `pool[a]` names slot 1 of
// generation 1: a stale trap, here at line 20. Every
// checked use of a link is a site: a bounds check (the slot within the
// length) and a stale one (the generation), and free has both too.
// stale.run.sim runs it: one trap, the reason code 7 that stale shares
// with unwrap (docs/avr.md §7) in the reserved word, and `k` never written.
struct Node { key: i16 }
static pool: Pool(Node, 1, gen) = Pool.new()
static var k: i16 = -1
static var b: ?&<u8 in pool> Node = None

fn main() {
    let a = pool.push(Node { key: 1 })
    pool.free(a)
    b = Some(pool.push(Node { key: 2 }))
    k = pool[a].key
}
