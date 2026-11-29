// sync.Spsc<T, N> (docs/cores.md §4): a queue from one core's program to
// another's, one producing program and one consuming program, for flat
// values (no reference at any depth, which the front end checks): what
// crosses is copied. doc.pdf, "Cores and threads": "The one exception is
// the family of shared sync types … which may be static and reachable
// from several programs because their implementations are lock-free or
// single-writer by construction". Made by `static q: shared Spsc<T, N> =
// Spsc.new()`, all of its bytes zero.
//
// Two forms, chosen at compile time by the element: an integer of at most
// 4 bytes with N at most 8 rides the SIO FIFO from the producer's core to
// the consumer's, one word per value (the hardware's 8 words are the
// queue; N only selects the form); anything else is a ring of N slots in
// the shared SRAM, its two counters (head, the pushes; tail, the pops)
// each written by one end and read by the other under SIO spinlock 31,
// held for that alone; the element is copied outside it, into a slot the
// other end does not touch until the counter says so.
//
// The ends: try_push and try_pop never wait; push and pop wait. Where no
// executor runs (a core block's program) `.block()` on them spins on the
// queue; an awaiting task of core 0's executor sleeps, and the other core
// wakes it through the FIFO's interrupt (sync.wake): a word comes on the
// FIFO form, the other end rings once on a ring.

use exec.event
use hal.cpu
use sync.wake

#[sync(cores)]
pub struct Spsc<T, N: usize> {
    buf: [T; N],
    head: u32,
    tail: u32,
    rx_wait: bool,
    tx_wait: bool,
}

// Whether T is an integer of at most 4 bytes, and the value as a FIFO word
// and back: built-ins the lowering folds and casts.
#[intrinsic] fn word_sized<T>() -> bool
#[intrinsic] fn word<T>(v: T) -> u32
#[intrinsic] fn of_word<T>(w: u32) -> T

// SIO spinlock 31: a read claims it (nonzero) or finds it taken (0), a
// write gives it back. fence() orders the counters against the slots on a
// core that may reorder stores (the M33); the M0+ does not.
fn lock() {
    while SIO_SPINLOCK31 == 0 {}
    cpu.fence()
}

fn unlock() {
    cpu.fence()
    SIO_SPINLOCK31 = 0
}

// The doorbell: one word to the other core, unless one is waiting there
// already (which wakes it as well).
#[isr_safe]
fn ring() {
    if SIO_FIFO_ST.rdy == 1 {
        SIO_FIFO_WR = 0
    }
    cpu.sev()
}

// The doorbell words this core's earlier waits left.
fn drain() {
    while SIO_FIFO_ST.vld == 1 {
        _ = SIO_FIFO_RD
    }
}

// Puts v in the queue, or gives false when it is full (v is dropped: "if
// core 1 is behind", doc.pdf's frames). The producer's end.
pub fn try_push<T, N: usize>(q: &Spsc<T, N>, v: T) -> bool {
    if word_sized<T>() {
        if N <= 8 {
            if SIO_FIFO_ST.rdy == 0 {
                return false
            }
            SIO_FIFO_WR = word(v)
            cpu.sev()
            return true
        }
    }
    let head = q.head
    lock()
    let tail = q.tail
    unlock()
    if head -% tail >= N as u32 {
        return false
    }
    q.buf[(head % (N as u32)) as usize] = v
    lock()
    q.head = head +% 1
    let waits = q.rx_wait
    q.rx_wait = false
    unlock()
    if waits {
        ring()
    }
    cpu.sev()
    true
}

// The oldest value, if there is one. The consumer's end.
pub fn try_pop<T, N: usize>(q: &Spsc<T, N>) -> Option<T> {
    if word_sized<T>() {
        if N <= 8 {
            if SIO_FIFO_ST.vld == 0 {
                return None
            }
            let v = of_word<T>(SIO_FIFO_RD)
            if q.tx_wait {
                lock()
                q.tx_wait = false
                unlock()
                ring()
            }
            return Some(v)
        }
    }
    let tail = q.tail
    lock()
    let head = q.head
    unlock()
    if head == tail {
        return None
    }
    let v = q.buf[(tail % (N as u32)) as usize]
    lock()
    q.tail = tail +% 1
    let waits = q.tx_wait
    q.tx_wait = false
    unlock()
    if waits {
        ring()
    }
    cpu.sev()
    Some(v)
}

// The values waiting, as the consumer sees them (the FIFO form: whether
// one is).
pub fn len<T, N: usize>(q: &Spsc<T, N>) -> usize {
    if word_sized<T>() {
        if N <= 8 {
            return SIO_FIFO_ST.vld as usize
        }
    }
    lock()
    let n = q.head -% q.tail
    unlock()
    n as usize
}

// Waits for a value and takes it: awaited on core 0's executor, or
// .block() where no executor runs.
pub async fn pop<T, N: usize>(q: &Spsc<T, N>) -> T {
    loop {
        if event.executor() {
            if word_sized<T>() && N <= 8 {
                wake.arm()
            } else {
                drain()
                lock()
                q.rx_wait = true
                unlock()
                wake.arm()
            }
        }
        if let Some(v) = try_pop(q) {
            return v
        }
        await event.pending()
    }
}

// Waits for room, then puts v in the queue.
pub async fn push<T, N: usize>(q: &Spsc<T, N>, v: T) {
    loop {
        if event.executor() {
            drain()
            lock()
            q.tx_wait = true
            unlock()
            wake.arm()
        }
        if try_push(q, v) {
            return
        }
        await event.pending()
    }
}

// ---- Channel and Watch between cores (docs/cores.md §4a) --------------------
//
// doc.pdf names Spsc, Channel and Watch the shared sync types. The full
// executor's Channel and Watch (exec.full) serve the tasks of one program
// and stay as they are; these are the forms two cores share: `static c:
// shared Channel<T, N> = Channel.new()` with `use sync.Channel`.

// SIO spinlock 30, held across a Channel's slot with this core's
// interrupts masked (an ISR of this core may send too, and must not find
// the lock held by the code it interrupted), as the pico-sdk's
// spin_lock_blocking does: a section of a few loads and stores.
#[isr_safe]
fn lock30() -> u8 {
    let s = cpu.mask()
    while SIO_SPINLOCK30 == 0 {}
    cpu.fence()
    s
}

#[isr_safe]
fn unlock30(s: u8) {
    cpu.fence()
    SIO_SPINLOCK30 = 0
    cpu.unmask(s)
}

// The waiters `who` names (bit k: a task of core k's program sleeps on
// the queue): this core's are woken here, the other core's rung.
#[isr_safe]
fn wake_who(who: u8) {
    if who & ((1 as u8) << (cpu.core_number() & 7)) != 0 {
        wake.local()
    }
    if who & ~((1 as u8) << (cpu.core_number() & 7)) != 0 {
        ring()
    }
}

// The bit of this core's program, in rx_wait or tx_wait.
#[isr_safe]
fn me() -> u8 { (1 as u8) << (cpu.core_number() & 7) }

// A queue of N values that any number of programs send into and one
// program receives from (MPSC). Its slots and counters change under SIO
// spinlock 30, so two cores sending at once each get a slot of their own
// and nothing is lost or written twice; the value is copied in and out
// inside the lock.
#[sync(cores)]
pub struct Channel<T, N: usize> {
    buf: [T; N],
    head: u32,      // the sends so far
    tail: u32,      // the receives so far
    rx_wait: u8,    // bit k: the receiver of core k's program sleeps
    tx_wait: u8,    // bit k: a sender of core k's program waits for room
}

// v into the channel, or false when it is full (v is not sent; the caller
// counts it). Any program, any task or ISR.
#[isr_safe]
pub fn try_send<T, N: usize>(c: &Channel<T, N>, v: T) -> bool {
    let s = lock30()
    let head = c.head
    if head -% c.tail >= N as u32 {
        unlock30(s)
        return false
    }
    c.buf[(head % (N as u32)) as usize] = v
    c.head = head +% 1
    let who = c.rx_wait
    c.rx_wait = 0
    unlock30(s)
    if who != 0 {
        wake_who(who)
    }
    cpu.sev()
    true
}

// The oldest value, if any. The receiving program's.
pub fn try_recv<T, N: usize>(c: &Channel<T, N>) -> Option<T> {
    let s = lock30()
    let tail = c.tail
    if c.head == tail {
        unlock30(s)
        return None
    }
    let v = c.buf[(tail % (N as u32)) as usize]
    c.tail = tail +% 1
    let who = c.tx_wait
    c.tx_wait = 0
    unlock30(s)
    if who != 0 {
        wake_who(who)
    }
    cpu.sev()
    Some(v)
}

// The values waiting.
pub fn queued<T, N: usize>(c: &Channel<T, N>) -> usize {
    let s = lock30()
    let n = c.head -% c.tail
    unlock30(s)
    n as usize
}

// Waits for a value and takes it: on the receiving program's executor
// (asleep, woken by a send on either core), or .block() where none runs.
pub async fn recv<T, N: usize>(c: &Channel<T, N>) -> T {
    loop {
        if event.executor() {
            drain()
            let s = lock30()
            c.rx_wait = c.rx_wait | me()
            unlock30(s)
            wake.arm()
        }
        if let Some(v) = try_recv(c) {
            return v
        }
        await event.pending()
    }
}

// Waits for room, then sends v.
pub async fn send<T, N: usize>(c: &Channel<T, N>, v: T) {
    loop {
        if event.executor() {
            drain()
            let s = lock30()
            c.tx_wait = c.tx_wait | me()
            unlock30(s)
            wake.arm()
        }
        if try_send(c, v) {
            return
        }
        await event.pending()
    }
}

// The latest value of a T that one program sets and any number of
// programs read: a seqlock. seq is odd while a set is under way; a reader
// copies the value between two reads of seq and takes it when both are
// the same even number, else it reads again (the writer never waits for
// a reader). Readers that sleep say so in rx_wait, under spinlock 31.
#[sync(cores)]
pub struct Watch<T> {
    val: T,
    seq: u32,
    rx_wait: u8,
}

// v is the latest value: every waiting reader, on either core, wakes.
// The writing program's (one).
pub fn set<T>(w: &Watch<T>, v: T) {
    let s0 = w.seq
    w.seq = s0 +% 1
    cpu.fence()
    w.val = v
    cpu.fence()
    w.seq = s0 +% 2
    lock()
    let who = w.rx_wait
    w.rx_wait = 0
    unlock()
    if who != 0 {
        wake_who(who)
    }
    cpu.sev()
}

// The latest value (the zero value before the first set), and the set it
// came from (0 before the first; it counts by two). Any program.
pub fn version<T>(w: &Watch<T>) -> u32 {
    loop {
        let s = w.seq
        if s & 1 == 0 {
            return s
        }
    }
}

pub fn get<T>(w: &Watch<T>) -> T {
    loop {
        let s1 = w.seq
        cpu.fence()
        let v = w.val
        cpu.fence()
        if s1 & 1 == 0 && w.seq == s1 {
            return v
        }
    }
}

// Waits for a value set after the wait began, and gives the latest one: a
// reader that is slower than the writer skips the values in between, and
// always ends at the latest.
pub async fn changed<T>(w: &Watch<T>) -> T {
    let seen = version(w)
    loop {
        if event.executor() {
            drain()
            lock()
            w.rx_wait = w.rx_wait | me()
            unlock()
            wake.arm()
        }
        if version(w) != seen {
            return get(w)
        }
        await event.pending()
    }
}

// What a reader of a Watch has seen: the set its last value came from.
pub struct Seen {
    at: u32,
}

// Nothing seen yet: the first newer() gives the first value set.
pub fn seen() -> Seen { Seen { at: 0 } }

// The latest value and the set it came from.
fn read_at<T>(w: &Watch<T>, at: &mut u32) -> T {
    loop {
        let s1 = w.seq
        cpu.fence()
        let v = w.val
        cpu.fence()
        if s1 & 1 == 0 && w.seq == s1 {
            at = s1
            return v
        }
    }
}

// Waits for a value set after the one s last saw (at once when there is
// one already), and gives the latest: a reader that keeps its Seen across
// its waits misses no last value, however slow it is, and always ends at
// the latest.
pub async fn newer<T>(w: &Watch<T>, s: &mut Seen) -> T {
    loop {
        if event.executor() {
            drain()
            lock()
            w.rx_wait = w.rx_wait | me()
            unlock()
            wake.arm()
        }
        if version(w) != s.at {
            return read_at(w, &mut s.at)
        }
        await event.pending()
    }
}
