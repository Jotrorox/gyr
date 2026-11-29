// The ring Spsc's contract on one core (docs/cores.md §4): values come
// out in order, a full ring drops what is pushed, len counts what waits,
// the counters wrap; the spinlock is free after each end.
use sync.Spsc

struct Pair {
    a: u32,
    b: u16,
}

static Q: shared Spsc<Pair, 3> = Spsc.new()
static W: shared Spsc<u32, 16> = Spsc.new()

#[test]
fn in_order_and_full_drops() {
    assert(Q.try_pop().is_none())
    assert(Q.try_push(Pair { a: 1, b: 10 }))
    assert(Q.try_push(Pair { a: 2, b: 20 }))
    assert(Q.try_push(Pair { a: 3, b: 30 }))
    assert(!Q.try_push(Pair { a: 4, b: 40 }))
    assert(Q.len() == 3)
    let p = Q.pop().block()
    assert(p.a == 1 && p.b == 10)
    assert(Q.try_push(Pair { a: 5, b: 50 }))
    var want: u32 = 2
    while let Some(q) = Q.try_pop() {
        assert(q.a == want || (want == 4 && q.a == 5))
        want += 1
    }
    assert(Q.len() == 0)
    assert(SIO_SPINLOCK_ST == 0)
}

#[test]
fn counters_wrap() {
    var i: u32 = 0
    while i < 100 {
        assert(W.try_push(i *% 7))
        assert(W.try_pop() == Some(i *% 7))
        i += 1
    }
    W.push(9).block()
    assert(W.len() == 1)
    assert(W.pop().block() == 9)
}
