// std.thread: workers on a host's threads (docs/threads.md). A #[thread]
// fn is the entry of a program of its own: its own statics (a block per
// thread, addressed through the TLS base), its own data stacks, its own
// executor when it is async. Programs share nothing but what crosses the
// typed queues, qput and qget, by copy, and the slots below.
//
//     #[thread] fn worker() {
//         loop {
//             let job = qget<Job>()
//             if job.n < 0 { break }
//             qput(Done { n: job.n, digits: count_digits(job.n) })
//         }
//     }
//
// spawn starts a thread of a thread fn's program in a free slot, join
// waits for its end and frees the slot; spawn_contained scopes a trap to
// the thread, and wait says how it ended, which is how a supervisor
// restarts a worker. thread.blocking (its own module, which waits in the
// executor's wake source) runs a thread fn that blocks (a C call) on a
// thread of its own and awaits what it gives. The OS's half (the futex,
// the join, the CPUs) is os.linux.mt's and os.macos.mt's.

use hal.host

pub const REQUIRES: Str = "threads"

// [threads] max (docs/threads.md §5.1): the slots, so the most threads at
// once, blocking's included.
pub const MAX: usize = 64

// [threads] workers: what workers() gives; 0 for "cores".
pub const WORKERS: u32 = 0

// [threads] queue: the values each type's queue holds (docs/threads.md §6).
pub const QUEUE: u32 = 256

// A thread: its slot and the generation of the thread in it.
pub struct Thread {
    slot: u32,
    gen: u32,
}

// No thread could start: every slot was taken (errno 0), or the OS
// refused (its errno).
pub struct Full {
    pub errno: i32,
}

// How a thread ended (wait).
pub struct Why {
    pub trapped: bool,
    pub reason: u8,
}

// The runtime's view of a slot (docs/threads.md §5): its offsets are
// what __mote_thread_spawn and a thread's end read and write.
const FREE: u32 = 0
const RUNNING: u32 = 1
const RETURNED: u32 = 2
const TRAPPED: u32 = 3

#[sync]
struct Slot {
    state: Atomic<u32>,
    tid: Atomic<u32>,
    reason: u32,
    flags: u32,
    notify: u32,
    gen: u32,
    result: u64,
    map: u64,
    map_len: u64,
    ds: u64,
    ds_len: u64,
    handle: u64,
}

#[sync]
struct Slots {
    s: [Slot; MAX],
    lock: Atomic<u32>,
}

static SLOTS: shared Slots = Slots.new()

// The thread fn f's program started on a new thread in the slot at
// slot (docs/threads.md §7): 0, or a negative errno. f names a thread fn.
#[intrinsic] fn start(f: fn(), slot: usize) -> i64
#[intrinsic] fn start_async(f: async fn(), slot: usize) -> i64
// The ended thread's mappings unmapped.
#[intrinsic] fn reap(slot: usize)

// The typed queues (docs/threads.md §6): v to T's queue, waiting while it
// is full; the oldest T, waiting while there is none; one if there is.
#[intrinsic] pub fn qput<T>(v: T)
#[intrinsic] pub fn qget<T>() -> T
#[intrinsic] pub fn qpoll<T>(out: &mut T) -> bool

// Starts a thread of f's program; Err when no slot is free or the OS
// refuses.
pub fn spawn(f: fn()) -> Result<Thread, Full> {
    let i = claim(0, 0)?
    let r = start(f, host.addr_of(&SLOTS.s[i]))
    started(i, r)
}

// The same, and a trap in the thread ends the thread alone: wait gives
// its reason.
pub fn spawn_contained(f: fn()) -> Result<Thread, Full> {
    let i = claim(1, 0)?
    let r = start(f, host.addr_of(&SLOTS.s[i]))
    started(i, r)
}

// Starts a thread of an async thread fn's program, which runs an
// executor of its own (docs/threads.md §2); its thread ends when the fn's
// task does.
pub fn spawn_async(f: async fn()) -> Result<Thread, Full> {
    let i = claim(0, 0)?
    let r = start_async(f, host.addr_of(&SLOTS.s[i]))
    started(i, r)
}

// A free slot, running, with these flags and notify descriptor + 1.
fn claim(flags: u32, notify: u32) -> Result<usize, Full> {
    lock(&SLOTS.lock)
    var i: usize = 0
    while i < MAX {
        if SLOTS.s[i].state.load() == FREE {
            SLOTS.s[i].state.store(RUNNING)
            SLOTS.s[i].flags = flags
            SLOTS.s[i].notify = notify
            SLOTS.s[i].reason = 0
            SLOTS.s[i].result = 0
            SLOTS.s[i].gen = SLOTS.s[i].gen +% 1
            unlock(&SLOTS.lock)
            return Ok(i)
        }
        i += 1
    }
    unlock(&SLOTS.lock)
    Err(Full { errno: 0 })
}

fn started(i: usize, r: i64) -> Result<Thread, Full> {
    if r < 0 {
        SLOTS.s[i].state.store(FREE)
        return Err(Full { errno: (0 - r) as i32 })
    }
    Ok(Thread { slot: i as u32, gen: SLOTS.s[i].gen })
}

// Waits until t's thread has ended; its slot is free again.
pub fn join(t: Thread) {
    var why = Why { trapped: false, reason: 0 }
    let _ = wait(t, &mut why)
}

// Waits until t's thread has ended, frees its slot, and says how: true
// when its fn returned; false when it trapped (a contained thread), with
// why.reason the trap's.
pub fn wait(t: Thread, why: &mut Why) -> bool {
    let i = t.slot as usize
    if i >= MAX || SLOTS.s[i].gen != t.gen || SLOTS.s[i].state.load() == FREE {
        stale()
    }
    ended(&SLOTS.s[i])
    let s = SLOTS.s[i].state.load()
    why.trapped = s == TRAPPED
    why.reason = SLOTS.s[i].reason as u8
    reap(host.addr_of(&SLOTS.s[i]))
    SLOTS.s[i].state.store(FREE)
    s != TRAPPED
}

fn stale() {
    let p: ?&u8 = None
    let _ = p.unwrap()
}

// The trap's name, as "mote: trap:" gives it.
pub fn name(why: &Why) -> &flash [u8] {
    if !why.trapped {
        return "returned"
    }
    match why.reason {
        0 => "overflow",
        1 => "div_zero",
        2 => "shift",
        3 => "bounds",
        4 => "unreachable",
        5 => "cancelled",
        6 => "unwrap",
        7 => "assert",
        8 => "stale",
        9 => "stack",
        _ => "unknown",
    }
}

// What thread.blocking works a slot with (docs/threads.md §5.2): a free
// slot claimed with notify (a descriptor + 1, which the thread's end
// writes a byte to), its address, whether its thread still runs, and its
// end: the thread waited for, its result, its memory unmapped, the slot
// free again.
pub fn claim_notify(notify: u32) -> Result<usize, Full> { claim(0, notify) }

pub fn slot_addr(i: usize) -> usize { host.addr_of(&SLOTS.s[i]) }

pub fn running(i: usize) -> bool { SLOTS.s[i].state.load() == RUNNING }

pub fn release(i: usize) { SLOTS.s[i].state.store(FREE) }

pub fn collect(i: usize) -> i64 {
    ended(&SLOTS.s[i])
    let v = SLOTS.s[i].result as i64
    reap(host.addr_of(&SLOTS.s[i]))
    SLOTS.s[i].state.store(FREE)
    v
}

// [threads] workers, else as many as the process's CPUs.
pub fn workers() -> u32 {
    if WORKERS != 0 { WORKERS } else { cores() }
}

// ---- the typed queues' code (docs/threads.md §6) ----------------------
//
// The lowering makes, per type T, the shared statics thread.q.T (a QHead)
// and thread.q.T.buf ([T; QUEUE]), and puts the copy of the value between
// a begin, which gives the slot with the lock held, and an end.

#[sync]
pub struct QHead {
    lock: Atomic<u32>,
    head: u32,
    n: u32,
    put_seq: Atomic<u32>,
    get_seq: Atomic<u32>,
    putters: u32,
    getters: u32,
}

pub fn put_begin(q: &QHead) -> u32 {
    lock(&q.lock)
    while q.n == QUEUE {
        let s = q.get_seq.load()
        q.putters = q.putters + 1
        unlock(&q.lock)
        park(&q.get_seq, s)
        lock(&q.lock)
        q.putters = q.putters - 1
    }
    let at = q.head + q.n
    if at >= QUEUE { at - QUEUE } else { at }
}

pub fn put_end(q: &QHead) {
    q.n = q.n + 1
    q.put_seq.add(1)
    let any = q.getters != 0
    unlock(&q.lock)
    if any {
        unpark(&q.put_seq)
    }
}

pub fn get_begin(q: &QHead) -> u32 {
    lock(&q.lock)
    while q.n == 0 {
        let s = q.put_seq.load()
        q.getters = q.getters + 1
        unlock(&q.lock)
        park(&q.put_seq, s)
        lock(&q.lock)
        q.getters = q.getters - 1
    }
    q.head
}

// The slot of the oldest value with the lock held, or QUEUE (the lock
// not held) when there is none.
pub fn poll_begin(q: &QHead) -> u32 {
    lock(&q.lock)
    if q.n == 0 {
        unlock(&q.lock)
        return QUEUE
    }
    q.head
}

pub fn get_end(q: &QHead) {
    q.head = if q.head + 1 == QUEUE { 0 } else { q.head + 1 }
    q.n = q.n - 1
    q.get_seq.add(1)
    let any = q.putters != 0
    unlock(&q.lock)
    if any {
        unpark(&q.get_seq)
    }
}

// The lock (Drepper's futex mutex, by exchange alone): 0 free, 1 held,
// 2 held with a thread parked on it.
fn lock(l: &Atomic<u32>) {
    if l.swap(1) == 0 {
        return
    }
    while l.swap(2) != 0 {
        park(l, 2)
    }
}

fn unlock(l: &Atomic<u32>) {
    if l.swap(0) == 2 {
        unpark(l)
    }
}
