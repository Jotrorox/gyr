// The full executor's part of exec.event (docs/exec.md §14): wakers, the
// per-event waker slots the HAL's waits register in, and the timer
// queue. One file for every part; the clock under it is clock.mt (AVR)
// or clock.arm.mt. A program on the micro executor lowers none of it:
// the HAL writes `if event.exec_full() { … } else { … }`, and only the
// branch of the program's executor is lowered (docs/exec.md §14.1).
//
// A waker is a task's ready bit: every static task slot has one, every
// #[pool(dynamic)] one for all its instances. An event's waker slot is
// an Atomic<u8> holding the waker of the task that waits for it, plus
// one (0: nobody). The task registers before it suspends; the interrupt
// that sees the event takes the slot and sets that one ready bit, so an
// event wakes exactly its waiter. The compiler checks that no event has
// two waiters (docs/exec.md §14.6).

use hal.cpu

// Whether async fn main runs on the full executor: a constant, and an
// `if` on it lowers only its branch (docs/exec.md §14.1).
#[intrinsic] #[isr_safe] pub fn exec_full() -> bool

// The ready mask, as wide as the program's wakers need (u8, u16, u32):
// wake_bits sets bits (in an ISR or anywhere), take_ready takes the whole
// mask and leaves it 0. Async lowering makes the mask and expands both.
#[intrinsic] #[isr_safe] pub fn wake_bits(m: u32)
#[intrinsic] pub fn take_ready() -> u32

// The timer queue: entry i is a deadline in ticks and its waker; one
// entry per waker at most, so the compiler sizes it to the wakers.
#[intrinsic] fn tq_when(i: u8) -> u32
#[intrinsic] fn tq_set_when(i: u8, at: u32)
#[intrinsic] fn tq_who(i: u8) -> u8
#[intrinsic] fn tq_set_who(i: u8, w: u8)

// The program's wakers, an immediate (docs/exec.md §14.2): with one the
// queue is one entry, and schedule and remove need no search or shift.
#[intrinsic] fn slots() -> u8

// The priority executors (docs/exec.md §15). prio(): whether the program
// has any, a constant, and an `if` on it lowers only its branch, so a
// program without them gets what it got before they existed. The others
// async lowering expands: take_level(e) takes executor e's ready mask
// (one atomic swap), poll_level(e, m) polls each of e's wakers whose bit
// m has (the waker being polled set first), pend_top() pends the highest
// executor's software interrupt, levels_start() gives the executors'
// interrupts their priorities and turns them on, top() is the highest
// executor (1 high, else 2 mid).
#[intrinsic] #[isr_safe] pub fn prio() -> bool
#[intrinsic] pub fn take_level(e: u8) -> u32
#[intrinsic] pub fn poll_level(e: u8, m: u32)
#[intrinsic] #[isr_safe] pub fn pend_top()
#[intrinsic] pub fn levels_start()
#[intrinsic] pub fn top() -> u8

// The waker of the task being polled: the executor sets it before each
// poll, and a wait registers it.
static var CURRENT: u8 = 0

// The alarm went off: the executor takes it and expires the queue.
static FIRED: Atomic<bool> = Atomic.new(false)

// The entries of the timer queue, sorted by deadline.
static var QUEUED: u8 = 0

pub fn set_current(w: u8) { CURRENT = w }

// The waker being polled, which a priority executor keeps and gives back
// to the task it preempted (docs/exec.md §15.3).
pub fn current() -> u8 { CURRENT }

// A section no other executor's task can enter: where the program has
// priority executors, the interrupts at the highest executor's priority
// and below masked (BASEPRI on ARMv8-M Main, every interrupt elsewhere),
// so a device interrupt above stays live; without them, nothing (tasks do
// not preempt each other). The timer queue and the Mutex use it
// (docs/exec.md §15.4).
pub fn lock() -> u8 {
    if prio() {
        cpu.mask_to(exec_ceiling())
    } else {
        0
    }
}

pub fn unlock(s: u8) {
    if prio() {
        cpu.unmask_to(s)
    }
}

// The task being polled, as a set of one waker (for the sync primitives
// whose waiters are a set: Mutex, Watch, PubSub).
pub fn me() -> u32 { (1 as u32) << CURRENT }

// Registers the task being polled as the waiter of the event whose waker
// slot this is. On the micro executor it does nothing: there every event
// polls every task (docs/exec.md §3.1). The two-waiters check reads these
// calls (docs/exec.md §14.6), so the HAL makes them on both executors.
pub fn register(slot: &Atomic<u8>) {
    if exec_full() {
        slot.store(CURRENT +% 1)
    }
}

// The event happened: its waiter, if any, is ready. In an ISR or anywhere.
// There are at most 32 wakers: the mask says so, and proves the shift.
#[isr_safe]
pub fn fire(slot: &Atomic<u8>) {
    if exec_full() {
        let w = slot.swap(0)
        if w != 0 {
            wake_bits((1 as u32) << ((w - 1) & 31))
        }
    }
}

// Whether the event a task registered for has come since (its waiter
// was taken from the slot).
pub fn fired(slot: &Atomic<u8>) -> bool { slot.load() == 0 }

// The alarm's interrupt: the executor expires the queue next. With
// priority executors the highest one does, at once (docs/exec.md §15.3),
// so a high task's deadline does not wait for thread mode.
#[isr_safe]
pub fn alarm_fired() {
    FIRED.store(true)
    if prio() {
        pend_top()
    }
}

pub fn take_fired() -> bool { FIRED.swap(false) }

pub fn fired_pending() -> bool { FIRED.load() }

// at has come: the clock is at it or past it (wrap-safe: deadlines lie
// less than 2^31 ticks ahead).
pub fn due(at: u32) -> bool { (now() -% at) as i32 >= 0 }

// schedule(at) in a section of lock(): timer.after's call where the
// program has priority executors, whose tasks share the queue
// (docs/exec.md §15.3).
pub fn queue(at: u32) {
    let s = lock()
    schedule(at)
    unlock(s)
}

// The task being polled wakes at tick at. A waker has one entry: an
// earlier deadline of its own is kept (the later one wakes it once more
// for nothing, and it registers again), a later one is replaced. The
// queue stays sorted, ties in arrival order; a new head arms the alarm.
pub fn schedule(at: u32) {
    let w = CURRENT
    let t = now()
    let rel = (at -% t) as i32
    if slots() == 1 {
        if QUEUED != 0 && (tq_when(0) -% t) as i32 <= rel {
            return
        }
        tq_set_when(0, at)
        tq_set_who(0, w)
        QUEUED = 1
        alarm(at)
        return
    }
    var i: u8 = 0
    while i < QUEUED {
        if tq_who(i) == w {
            if (tq_when(i) -% t) as i32 <= rel {
                return
            }
            remove(i)
            break
        }
        i += 1
    }
    var k = QUEUED
    while k > 0 && (tq_when(k - 1) -% t) as i32 > rel {
        tq_set_when(k, tq_when(k - 1))
        tq_set_who(k, tq_who(k - 1))
        k -= 1
    }
    tq_set_when(k, at)
    tq_set_who(k, w)
    QUEUED += 1
    if k == 0 {
        alarm(at)
    }
}

fn remove(i: u8) {
    var k = i
    while k + 1 < QUEUED {
        tq_set_when(k, tq_when(k + 1))
        tq_set_who(k, tq_who(k + 1))
        k += 1
    }
    QUEUED -= 1
}

// The executor's, after the alarm: every entry whose deadline has come
// wakes its waker and leaves the queue; the alarm is armed for the new
// head. With priority executors the highest one calls it, in a section of
// lock() (exec.full's timer_queue_top).
pub fn expire() {
    while QUEUED > 0 && due(tq_when(0)) {
        wake_bits((1 as u32) << tq_who(0))
        if slots() == 1 {
            QUEUED = 0   // the one entry: nothing to shift
        } else {
            remove(0)
        }
    }
    if QUEUED > 0 {
        alarm(tq_when(0))
    }
}

// Wakes the tasks of a set of wakers (Mutex, Watch, PubSub). Where no
// full executor runs (a test, .block()), what the micro executor's wake
// does.
#[isr_safe]
pub fn wake_set(m: u32) {
    if exec_full() {
        wake_bits(m)
    } else {
        wake()
    }
}

// Whether the program runs an executor at all (async fn main, on either
// one): a constant, folded like exec_full. A core block's program runs
// none (docs/cores.md §5).
#[intrinsic] #[isr_safe] pub fn executor() -> bool
