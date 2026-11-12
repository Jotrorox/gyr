// mote: test
// The trapping form of Pool(T, N, gen) (docs/bytes.md §5.2), each test
// from reset: a dereference through a stale link traps (stale) at the
// expression that names the slot; so does a second free through the same
// link (a double free); a push into a full pool with no free slot traps
// (bounds); and the ? form of the same stale link is None, which passes.
struct Node { key: i16 }
static pool: Pool(Node, 2, gen) = Pool.new()

#[test]
fn checked_form_is_none() {
    let a = pool.push(Node { key: 1 })
    let l = Some(a)
    pool.free(a)
    assert(l.is_none())
}

#[test]
fn stale_dereference() {
    let a = pool.push(Node { key: 1 })
    pool.free(a)
    assert(pool[a].key == 1) // error@+0: trap stale in test stale_dereference
}

#[test]
fn double_free() {
    let a = pool.push(Node { key: 1 })
    pool.free(a)
    pool.free(a) // error@+0: trap stale in test double_free
}

#[test]
fn full_pool() {
    pool.push(Node { key: 1 })
    pool.push(Node { key: 2 })
    pool.push(Node { key: 3 }) // error@+0: trap bounds in test full_pool
}
