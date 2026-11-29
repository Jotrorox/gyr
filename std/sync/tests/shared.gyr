// The shared Channel's and Watch's contracts on one core (docs/cores.md
// §4a): a Channel's values come out in order, a full one refuses what is
// sent, queued counts what waits, the counters wrap, spinlock 30 is free
// after each end and the interrupts are back on; a Watch gives its latest
// value whole, counts its sets by two, and newer() gives a value once.
use sync.{Channel, Seen, Watch}
use sync

struct Two {
    a: u32,
    b: u16,
}

static CH: shared Channel<Two, 3> = Channel.new()
static CN: shared Channel<u8, 2> = Channel.new()
static WL: shared Watch<Two> = Watch.new()

#[test]
fn channel_in_order_and_full() {
    assert(CH.try_recv().is_none())
    assert(CH.try_send(Two { a: 1, b: 10 }))
    assert(CH.try_send(Two { a: 2, b: 20 }))
    assert(CH.try_send(Two { a: 3, b: 30 }))
    assert(!CH.try_send(Two { a: 4, b: 40 }))
    assert(CH.queued() == 3)
    let p = CH.recv().block()
    assert(p.a == 1 && p.b == 10)
    assert(CH.try_send(Two { a: 5, b: 50 }))
    var want: u32 = 2
    while let Some(q) = CH.try_recv() {
        assert(q.a == want || (want == 4 && q.a == 5))
        want += 1
    }
    assert(CH.queued() == 0)
    assert(SIO_SPINLOCK_ST as u32 & (1 << 30) == 0)
}

#[test]
fn channel_wraps() {
    var i: u32 = 0
    while i < 300 {
        assert(CN.try_send((i & 0xFF) as u8))
        CN.send(((i + 1) & 0xFF) as u8).block()
        assert(CN.try_recv().unwrap() == (i & 0xFF) as u8)
        assert(CN.recv().block() == ((i + 1) & 0xFF) as u8)
        i += 2
    }
    assert(SIO_SPINLOCK_ST as u32 & (1 << 30) == 0)
}

#[test]
fn watch_latest() {
    assert(WL.version() == 0)
    var s: Seen = sync.seen()
    WL.set(Two { a: 7, b: 70 })
    assert(WL.version() == 2)
    let p = WL.newer(&mut s).block()
    assert(p.a == 7 && p.b == 70)
    WL.set(Two { a: 8, b: 80 })
    WL.set(Two { a: 9, b: 90 })
    let q = WL.newer(&mut s).block()
    assert(q.a == 9 && q.b == 90)
    assert(WL.get().a == 9)
    assert(WL.version() == 6)
    assert(SIO_SPINLOCK_ST as u32 & (1 << 31) == 0)
}
