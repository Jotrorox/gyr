// The full executor's sync primitives (doc.pdf, "Concurrency": "the sync
// primitives Signal<T>, Channel<T, N>, Mutex<T> (cooperative, await-able,
// within one program), PubSub<T, N>, Watch<T>"; docs/exec.md §14.7). Each
// is a #[sync] struct, made by `static s: S<…> = S.new()`: all of its
// bytes zero, no allocation. Its fields are written through a shared
// reference by these functions alone (a sync struct's fields are its
// module's); what an ISR may call is #[isr_safe] and runs its few stores
// in a masked section (hal.cpu's mask and unmask), so ISRs and tasks, and
// ISRs of different priorities, never see half an update.
//
// A wait registers its task before it tests its condition, so whatever
// changes the condition after the test wakes it: one waker slot
// (exec.event's register and fire) where a primitive has one waiter, a
// set of wakers (an Atomic<u32> of ready bits) where it has several.

use exec.event
use hal.cpu

// ---- Signal<T>: one value, one waiter, the latest value wins ----------------

#[sync]
pub struct Signal<T> {
    value: T,
    full: bool,
    waiter: Atomic<u8>,
}

// Sets the signal's value; a value nobody took yet is replaced. In an ISR
// or anywhere.
#[isr_safe]
pub fn signal<T>(s: &Signal<T>, v: T) {
    let m = cpu.mask()
    s.value = v
    s.full = true
    cpu.unmask(m)
    event.fire(&s.waiter)
}

// Whether a value is waiting.
pub fn signaled<T>(s: &Signal<T>) -> bool { s.full }

// The value, if one is waiting, and the signal empty again.
#[isr_safe]
pub fn try_take<T>(s: &Signal<T>) -> Option<T> {
    let m = cpu.mask()
    let full = s.full
    let v = s.value
    s.full = false
    cpu.unmask(m)
    if full { Some(v) } else { None }
}

// Waits for a value and takes it. One task waits on a signal (the
// two-waiters check, docs/exec.md §14.6).
pub async fn wait<T>(s: &Signal<T>) -> T {
    loop {
        event.register(&s.waiter)
        if let Some(v) = try_take(s) {
            return v
        }
        await event.pending()
    }
}

// ---- Channel<T, N>: a bounded queue, ISR producers, one receiver ------------

#[sync]
pub struct Channel<T, N: usize> {
    buf: [T; N],
    head: usize,
    len: usize,
    rx: Atomic<u8>,
    tx: Atomic<u8>,
}

// Puts v at the end, or gives false when the channel is full (v is not
// sent). In an ISR or anywhere; any number of producers.
#[isr_safe]
pub fn try_send<T, N: usize>(c: &Channel<T, N>, v: T) -> bool {
    let m = cpu.mask()
    let ok = c.len < N
    if ok {
        c.buf[(c.head + c.len) % N] = v
        c.len += 1
    }
    cpu.unmask(m)
    if ok {
        event.fire(&c.rx)
    }
    ok
}

// The first value, if there is one.
#[isr_safe]
pub fn try_recv<T, N: usize>(c: &Channel<T, N>) -> Option<T> {
    let m = cpu.mask()
    if c.len == 0 {
        cpu.unmask(m)
        return None
    }
    let v = c.buf[c.head % N]
    c.head = (c.head + 1) % N
    c.len -= 1
    cpu.unmask(m)
    event.fire(&c.tx)
    Some(v)
}

// The values waiting.
pub fn queued<T, N: usize>(c: &Channel<T, N>) -> usize { c.len }

// Waits until there is room, then sends v. One task sends with send at a
// time; ISRs and other tasks use try_send.
pub async fn send<T, N: usize>(c: &Channel<T, N>, v: T) {
    loop {
        event.register(&c.tx)
        if try_send(c, v) {
            return
        }
        await event.pending()
    }
}

// Waits for a value and takes it. The channel has one receiver.
pub async fn recv<T, N: usize>(c: &Channel<T, N>) -> T {
    loop {
        event.register(&c.rx)
        if let Some(v) = try_recv(c) {
            return v
        }
        await event.pending()
    }
}

// ---- Mutex<T>: cooperative, await-able, within one program -----------------

// Tasks only: no function here is #[isr_safe], so an ISR that locks a
// Mutex is refused (docs/calls.md §2). Tasks of one executor do not
// preempt each other, so the lock itself is a plain flag; tasks of two
// executors (docs/exec.md §15.5) take it in event.lock()'s section, which
// is nothing in a program without priority executors.
#[sync]
pub struct Mutex<T> {
    lock: Lock,
    value: T,
}

#[sync]
pub struct Lock {
    locked: bool,
    waiters: u32,
}

// The lock, held: affine, so it is given back on every path, with
// release() or, when the task holding it is cancelled, by the cancel glue
// (release is its closer, a generic one, docs/async.md §7). It may be held
// across awaits; g.value() is the value it guards.
pub affine struct Guard<T> {
    m: &Mutex<T>,
}

// Waits until the mutex is free, and takes it. Waiters are woken
// together when it is released, and the first one polled takes it
// (lowest waker first): no queue, and no fairness among the waiters.
pub async fn lock<T>(m: &Mutex<T>) -> Guard<T> {
    loop {
        if event.prio() {
            if take(&m.lock) {
                return Guard { m: m }
            }
        } else {
            if !m.lock.locked {
                m.lock.locked = true
                return Guard { m: m }
            }
            m.lock.waiters = m.lock.waiters | event.me()
        }
        await event.pending()
    }
}

// With priority executors: takes the lock if it is free, else adds the
// task being polled to its waiters, in a section of event.lock().
fn take(l: &Lock) -> bool {
    let s = event.lock()
    let free = !l.locked
    if free {
        l.locked = true
    } else {
        l.waiters = l.waiters | event.me()
    }
    event.unlock(s)
    free
}

// The lock if it is free.
pub fn try_lock<T>(m: &Mutex<T>) -> Option<Guard<T>> {
    if event.prio() {
        let s = event.lock()
        let free = !m.lock.locked
        m.lock.locked = true
        event.unlock(s)
        return if free { Some(Guard { m: m }) } else { None }
    }
    if m.lock.locked {
        return None
    }
    m.lock.locked = true
    Some(Guard { m: m })
}

// The value the lock guards, through the guard that holds it.
pub fn value<T>(g: &Guard<T>) -> &mut T { &mut g.m.value }

// Gives the lock back (the guard's closer).
pub fn release<T>(g: Guard<T>) {
    let Guard { m } = g
    let l = &m.lock
    if event.prio() {
        let s = event.lock()
        l.locked = false
        let w = l.waiters
        l.waiters = 0
        event.unlock(s)
        event.wake_set(w)
    } else {
        l.locked = false
        let w = l.waiters
        l.waiters = 0
        event.wake_set(w)
    }
}

// ---- Watch<T>: the latest value; each receiver sees every change ------------

#[sync]
pub struct Watch<T> {
    value: T,
    version: u32,
    waiters: Atomic<u32>,
}

// A receiver: what it has seen. Changes before receiver() do not count.
pub struct Seen<T> {
    w: &Watch<T>,
    version: u32,
}

// Sets the value: every receiver waiting is woken. In an ISR or anywhere.
#[isr_safe]
pub fn set<T>(w: &Watch<T>, v: T) {
    let m = cpu.mask()
    w.value = v
    w.version +%= 1
    cpu.unmask(m)
    event.wake_set(w.waiters.swap(0))
}

// The value now.
#[isr_safe]
pub fn get<T>(w: &Watch<T>) -> T {
    let m = cpu.mask()
    let v = w.value
    cpu.unmask(m)
    v
}

pub fn receiver<T>(w: &Watch<T>) -> Seen<T> { Seen { w: w, version: w.version } }

// Waits for a value set after the call, and gives it (doc.pdf's
// `latest.changed()`): what the wait has seen is its own, so each task
// waiting gets the change. A value set between two calls is not waited
// for again; a receiver (below) keeps what it saw between its waits.
pub async fn changed<T>(w: &Watch<T>) -> T {
    let m = cpu.mask()
    let seen = w.version
    cpu.unmask(m)
    loop {
        w.waiters.or(event.me())
        let s = cpu.mask()
        let ver = w.version
        let v = w.value
        cpu.unmask(s)
        if ver != seen {
            return v
        }
        await event.pending()
    }
}

// Waits until the value changes after what r saw, and gives it. A receiver
// that was slow sees the latest value, not every one in between.
pub async fn newer<T>(r: &mut Seen<T>) -> T {
    loop {
        r.w.waiters.or(event.me())
        let m = cpu.mask()
        let ver = r.w.version
        let v = r.w.value
        cpu.unmask(m)
        if ver != r.version {
            r.version = ver
            return v
        }
        await event.pending()
    }
}

// ---- PubSub<T, N>: every subscriber gets every message, N kept -------------

// The last N messages are kept; a subscriber that falls more than N
// behind lags: it goes on at the oldest message still kept, and counts
// what it missed (lost()). Publishing never waits. The ring and each
// subscriber keep their slot index beside their count, so no u32 % N (a
// library division on AVR) runs.
#[sync]
pub struct PubSub<T, N: usize> {
    buf: [T; N],
    next: u32,          // messages published (modulo 2^32)
    head: usize,        // where the next one goes: next % N, kept beside it
    waiters: Atomic<u32>,
}

pub struct Subscriber<T, N: usize> {
    p: &PubSub<T, N>,
    at: u32,            // the next message it takes, counted as next is
    idx: usize,         // its slot: at % N
    lost: u32,
}

// i + 1 modulo N.
fn step<N: usize>(i: usize) -> usize { if i + 1 == N { 0 } else { i + 1 } }

// Publishes v to every subscriber. In an ISR or anywhere.
#[isr_safe]
pub fn publish<T, N: usize>(p: &PubSub<T, N>, v: T) {
    let m = cpu.mask()
    p.buf[p.head] = v
    p.head = step<N>(p.head)
    p.next +%= 1
    cpu.unmask(m)
    event.wake_set(p.waiters.swap(0))
}

// A subscriber: the messages published from now on.
pub fn subscribe<T, N: usize>(p: &PubSub<T, N>) -> Subscriber<T, N> {
    let m = cpu.mask()
    let at = p.next
    let idx = p.head
    cpu.unmask(m)
    Subscriber { p: p, at: at, idx: idx, lost: 0 }
}

// The next message, if one was published since the last.
pub fn try_next<T, N: usize>(s: &mut Subscriber<T, N>) -> Option<T> {
    let m = cpu.mask()
    let next = s.p.next
    var behind = next -% s.at
    if behind == 0 {
        cpu.unmask(m)
        return None
    }
    if behind > N as u32 {
        // lagging: on at the oldest message kept, which is where the next
        // one goes
        s.lost +%= behind -% N as u32
        behind = N as u32
        s.idx = s.p.head
    }
    let v = s.p.buf[s.idx]
    s.idx = step<N>(s.idx)
    s.at = next -% behind +% 1
    cpu.unmask(m)
    Some(v)
}

// Waits for the next message.
pub async fn next<T, N: usize>(s: &mut Subscriber<T, N>) -> T {
    loop {
        s.p.waiters.or(event.me())
        if let Some(v) = try_next(s) {
            return v
        }
        await event.pending()
    }
}

// The messages this subscriber missed by lagging.
pub fn lost<T, N: usize>(s: &Subscriber<T, N>) -> u32 { s.lost }
