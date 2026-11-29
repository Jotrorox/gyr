// The sync primitives' contracts (docs/exec.md §14.7), each from a task's
// side and, for the #[isr_safe] ones, as an ISR calls them (a plain call
// here: the masked section nests).
use exec.full.{Channel, Mutex, PubSub, Signal, Watch}
use hal.cpu

static SIG: Signal<u16> = Signal.new()
static CH: Channel<u8, 4> = Channel.new()
static MX: Mutex<u32> = Mutex.new()
static W: Watch<u16> = Watch.new()
static PS: PubSub<u8, 3> = PubSub.new()

#[test]
fn signal_latest_wins() {
    assert(!SIG.signaled())
    assert(SIG.try_take().is_none())
    SIG.signal(1)
    SIG.signal(2)
    assert(SIG.signaled())
    assert(SIG.wait().block() == 2)
    assert(!SIG.signaled())
}

#[test]
fn channel_fifo_and_full() {
    var i: u8 = 0
    while i < 4 {
        assert(CH.try_send(10 + i))
        i += 1
    }
    assert(!CH.try_send(99))   // full: refused, not lost
    assert(CH.queued() == 4)
    assert(CH.recv().block() == 10)
    assert(CH.try_send(14))    // around the end of the ring
    var want: u8 = 11
    while want < 15 {
        assert(CH.try_recv() == Some(want))
        want += 1
    }
    assert(CH.try_recv().is_none())
    CH.send(7).block()
    assert(CH.recv().block() == 7)
}

#[test]
fn mutex_guards() {
    let g = MX.lock().block()
    assert(MX.try_lock().is_none())   // held
    let v = g.value()
    v = 41
    g.release()
    let h = MX.try_lock()
    match h {
        Some(g2) => {
            assert(g2.value() == 41)
            let w = g2.value()
            w = 42
            assert(g2.value() == 42)
            g2.release()
        }
        None => assert(false),
    }
}

#[test]
fn watch_sees_changes() {
    var r = W.receiver()
    W.set(5)
    assert(r.newer().block() == 5)
    W.set(6)
    W.set(7)   // a slow receiver sees the latest
    assert(r.newer().block() == 7)
    assert(W.get() == 7)
}

#[test]
fn pubsub_every_subscriber_and_lag() {
    var a = PS.subscribe()
    var b = PS.subscribe()
    PS.publish(1)
    PS.publish(2)
    assert(a.next().block() == 1)
    assert(a.next().block() == 2)
    assert(b.next().block() == 1)
    PS.publish(3)
    PS.publish(4)
    PS.publish(5)
    // b is at 2 of 5 published, 3 kept: 2 is gone, 3 4 5 are there.
    assert(b.next().block() == 3)
    assert(b.lost() == 1)
    assert(a.next().block() == 3)
    assert(a.lost() == 0)
    assert(a.try_next() == Some(4))
    assert(b.try_next() == Some(4))
}

#[test]
fn masks_nest() {
    let outer = cpu.mask()
    let inner = cpu.mask()
    cpu.unmask(inner)
    cpu.unmask(outer)
    assert(CH.try_send(1))
    assert(CH.try_recv() == Some(1))
}
