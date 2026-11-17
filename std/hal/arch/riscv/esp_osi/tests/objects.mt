// The semaphores, queues and threads' waits of the blob OS layer
// (docs/blob_osi.md §5.2-§5.5), and the table's arithmetic entries.
use std.test
use hal.arch.riscv.esp_osi.objects as o

// H is heap.mt's: the test files are one module
static var S: o.Sems = o.NO_SEMS
static var Q: o.Queues = o.NO_QUEUES
static var T: o.Threads = o.NO_THREADS

#[test]
fn sem_counts_between_zero_and_max() {
    S = o.NO_SEMS
    let s = o.sem_new(&mut S, 2, 1)
    assert(s == 1)
    assert(o.sem_try_take(&mut S, s))
    assert(!o.sem_try_take(&mut S, s))     // would block
    assert(o.sem_give(&mut S, s) && o.sem_give(&mut S, s))
    assert(!o.sem_give(&mut S, s))         // at max: xSemaphoreGive's pdFALSE
    // a mutex is a semaphore of max 1 that starts given
    let m = o.sem_new(&mut S, 1, 1)
    assert(m == 2 && o.sem_try_take(&mut S, m) && !o.sem_try_take(&mut S, m))
    assert(o.sem_new(&mut S, 0, 0) == 0 && o.sem_new(&mut S, 1, 2) == 0)
}

#[test]
fn sem_ids_are_reused_and_bounded() {
    S = o.NO_SEMS
    var i: usize = 0
    while i < o.SEMS {
        assert(o.sem_new(&mut S, 1, 0) == i as u32 + 1)
        i += 1
    }
    assert(o.sem_new(&mut S, 1, 0) == 0)
    o.sem_free(&mut S, 5)
    assert(o.sem_new(&mut S, 1, 0) == 5)
    // ids that are not handles
    assert(!o.sem_give(&mut S, 0) && !o.sem_try_take(&mut S, 25))
}

#[test]
fn queue_ring_in_the_heap() {
    o.heap_init(&mut H, 1024)
    Q = o.NO_QUEUES
    let first = o.alloc(&mut H, 8)     // so the ring does not start at 0
    let q = o.queue_new(&mut Q, &mut H, 3, 12)
    assert(first == 1 && q == 1 && o.queue_item(&Q, q) == 12)
    // the ring is 36 bytes at offset 8
    assert(o.queue_slot(&Q, q, true).is_none())          // empty
    assert(o.queue_slot(&Q, q, false).unwrap() == 8)
    o.queue_done(&mut Q, q, false)
    assert(o.queue_slot(&Q, q, false).unwrap() == 20)
    o.queue_done(&mut Q, q, false)
    o.queue_done(&mut Q, q, false)
    assert(o.queue_slot(&Q, q, false).is_none())         // full
    assert(o.queue_slot(&Q, q, true).unwrap() == 8)
    o.queue_done(&mut Q, q, true)
    // the next send wraps round to the slot just read
    assert(o.queue_slot(&Q, q, false).unwrap() == 8)
    assert(o.queue_slot(&Q, q, true).unwrap() == 20)
    o.queue_free(&mut Q, &mut H, q)
    assert(H.used == 8 && o.queue_item(&Q, q) == 0)
    assert(o.queue_new(&mut Q, &mut H, 0, 4) == 0 && o.queue_new(&mut Q, &mut H, 100, 100) == 0)
}

#[test]
fn threads_wait_and_are_woken() {
    T = o.NO_THREADS
    let a = o.thread_new(&mut T, 23)
    let b = o.thread_new(&mut T, 22)
    assert(a == 1 && b == 2)
    o.wait_on(&mut T, a, o.W_RECV, 3, false, 0)
    o.wait_on(&mut T, b, o.W_RECV, 3, true, 5000)
    assert(o.waiters(&mut T, o.W_SEND, 3) == 0)
    assert(o.waiters(&mut T, o.W_RECV, 3) == 3)      // both, bits 0 and 1
    assert(o.waiters(&mut T, o.W_RECV, 3) == 0)      // and no longer waiting
    o.thread_end(&mut T, a)
    assert(o.thread_new(&mut T, 1) == 1)
    assert(o.thread_new(&mut T, 1) == 3 && o.thread_new(&mut T, 1) == 4)
    assert(o.thread_new(&mut T, 1) == 0)
}

#[test]
fn deadlines_across_the_clock_wrap() {
    assert(o.passed(100, 100) && o.passed(101, 100) && !o.passed(99, 100))
    assert(o.passed(5, 0xFFFF_FFF0) && !o.passed(0xFFFF_FFF0, 5))
}

#[test]
fn lp_clock_conversions() {
    // a 1 MHz cycle is two half-microseconds; the fraction carries
    assert(o.lp_to_hus(1000, 0) == 2000)
    assert(o.lp_to_hus(0, (1 << 19) + 5) == (5 << 32) | 1)
    assert(o.hus_to_lp(2000) == 1000 && o.hus_to_lp(3) == 1)
}

#[test]
fn rand_is_xorshift32() {
    // Marsaglia's 13, 17, 5 from 1
    let a = o.rand_next(1)
    let b = o.rand_next(a)
    assert(a == 270369 && b == 67634689)
    assert(o.rand_next(0) == 270369)
}

#[test]
fn mac_from_the_efuse_words() {
    var mac: [u8; 6] = [0; 6]
    o.mac_of(0x3344_5566, 0x0000_1122, &mut mac)
    assert(mac[0] == 0x11 && mac[1] == 0x22 && mac[2] == 0x33)
    assert(mac[3] == 0x44 && mac[4] == 0x55 && mac[5] == 0x66)
}
