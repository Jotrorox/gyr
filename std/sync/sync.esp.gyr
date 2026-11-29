// sync.Spsc<T, N> on an ESP part with two cores (docs/cores.md §4, §11:
// the ESP32-C6's HP core and its LP core): a ring of N slots in the region
// both cores reach (SHARED: lp_sram), for flat values, one producing
// program and one consuming program. Its two counters are each written by
// one end alone (head, the pushes, by the producer; tail, the pops, by the
// consumer) and read by the other: a word's store is whole on both cores,
// so the ring needs no lock, and fence() orders a slot against the
// counter that hands it over. The C6 has no interrupt between its cores
// that a program's executor could sleep on (the LP core's request to the
// HP core is the PMU's, a wake from deep sleep): an awaited end looks at
// the ring again at each wake of its executor (the micro executor's every
// tick), and .block() spins on it. Channel and Watch between the cores are
// not here yet (docs/cores.md §11).

use exec.event
use hal.cpu

pub const REQUIRES: Str = "cores"

#[sync(cores)]
pub struct Spsc<T, N: usize> {
    buf: [T; N],
    head: u32,
    tail: u32,
}

// Puts v in the queue, or gives false when it is full (v is dropped). The
// producer's end.
pub fn try_push<T, N: usize>(q: &Spsc<T, N>, v: T) -> bool {
    let head = q.head
    let tail = q.tail
    if head -% tail >= N as u32 {
        return false
    }
    q.buf[(head % (N as u32)) as usize] = v
    cpu.fence()
    q.head = head +% 1
    true
}

// The oldest value, if there is one. The consumer's end.
pub fn try_pop<T, N: usize>(q: &Spsc<T, N>) -> Option<T> {
    let tail = q.tail
    let head = q.head
    if head == tail {
        return None
    }
    cpu.fence()
    let v = q.buf[(tail % (N as u32)) as usize]
    cpu.fence()
    q.tail = tail +% 1
    Some(v)
}

// The values waiting.
pub fn len<T, N: usize>(q: &Spsc<T, N>) -> usize {
    (q.head -% q.tail) as usize
}

// Waits for a value and takes it.
pub async fn pop<T, N: usize>(q: &Spsc<T, N>) -> T {
    loop {
        if let Some(v) = try_pop(q) {
            return v
        }
        await event.pending()
    }
}

// Waits for room, then puts v in the queue.
pub async fn push<T, N: usize>(q: &Spsc<T, N>, v: T) {
    loop {
        if try_push(q, v) {
            return
        }
        await event.pending()
    }
}
