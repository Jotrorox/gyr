// The blob OS layer's objects (docs/blob_osi.md §5): the state behind the
// OSI tables Espressif's BLE controller and Wi-Fi driver are given
// (docs/wifi.md §3.1), as plain tables with no
// executor, no interrupt and no C in them, so that `mote test` runs them
// on any part. hal.arch.riscv.esp_osi holds one of each as a static and
// turns a would-block answer into a wait on the executor.
//
// Handles are ids: an object's index plus one, so 0 is never a handle and
// C's null stays "none". Heap addresses are offsets into the [c]
// blob_heap: the C half adds them to the heap's address.

// ---- the blob heap: first fit over a table of blocks ----------------------

// Blocks the heap is cut into at most (used and free). A split that would
// need one more gives the whole free block instead. (Whether the Wi-Fi
// driver's allocations fit is the board's to say, heap_fails(): a larger
// table costs every blob image its code, docs/wifi.md §11.)
pub const HEAP_BLOCKS: usize = 96

// Every allocation's size and offset is a multiple of this: the largest
// alignment of the ilp32 ABI (u64 and double).
pub const HEAP_ALIGN: u32 = 8

// The largest heap: heap_init cuts a larger one to it. Every offset and
// size below is at most this, so their sums and differences cannot wrap
// and are written +% and -%.
pub const HEAP_LIMIT: u32 = 0x0100_0000

// The blocks in the order of their offsets, covering [0, size) without a
// gap: block k starts at at[k] (a multiple of HEAP_ALIGN, bit 0 set while
// it is used, so a used block's entry is the offset alloc gave) and ends
// where block k + 1 starts, the last at size. used and peak in bytes,
// fails the allocations refused.
pub struct Heap {
    pub at: [u32; HEAP_BLOCKS],
    pub n: usize,
    pub size: u32,
    pub used: u32,
    pub peak: u32,
    pub fails: u32,
}

pub const EMPTY_HEAP: Heap = Heap { at: [0; HEAP_BLOCKS], n: 0, size: 0, used: 0, peak: 0, fails: 0 }

// The heap of size bytes (at most HEAP_LIMIT), all of it free.
pub fn heap_init(h: &mut Heap, size: u32) {
    h.size = if size > HEAP_LIMIT { HEAP_LIMIT } else { size & ~(HEAP_ALIGN - 1) }
    h.n = 1
    h.at[0] = 0
    h.used = 0
    h.peak = 0
    h.fails = 0
}

// Each function below takes the number of blocks as n, which never
// passes HEAP_BLOCKS (the test that says so bounds its indices).

// Block k's size (0 for no such block).
pub fn size_of(h: &Heap, k: usize) -> u32 {
    var n = h.n
    if n > HEAP_BLOCKS {
        n = HEAP_BLOCKS
    }
    if k >= n {
        return 0
    }
    var e = h.size
    let j = k + 1
    if j < n {
        e = h.at[j]
    }
    (e & ~1) -% (h.at[k] & ~1)
}

// The index of the used block alloc gave as off1, or HEAP_BLOCKS.
fn find(h: &Heap, off1: u32) -> usize {
    var n = h.n
    if n > HEAP_BLOCKS {
        n = HEAP_BLOCKS
    }
    var k: usize = 0
    while k < n {
        if h.at[k] == off1 {
            return k
        }
        k += 1
    }
    HEAP_BLOCKS
}

// Boundary k gone: the block before it takes its bytes.
fn close_at(h: &mut Heap, k: usize) {
    var n = h.n
    if n > HEAP_BLOCKS {
        n = HEAP_BLOCKS
    }
    var i = k
    while i < n {
        let j = i + 1
        if j < n {
            h.at[i] = h.at[j]
        }
        i = j
    }
    h.n = n -% 1
}

// size bytes: their offset plus one, or 0 when no free block is large
// enough (malloc's NULL). A split that would need one more entry than
// the table has gives the whole free block.
pub fn alloc(h: &mut Heap, size: u32) -> u32 {
    var n = h.n
    if n > HEAP_BLOCKS {
        n = HEAP_BLOCKS
    }
    if size <= h.size {
        let need = if size == 0 { HEAP_ALIGN } else { (size +% (HEAP_ALIGN - 1)) & ~(HEAP_ALIGN - 1) }
        var k: usize = 0
        while k < n {
            let a = h.at[k]
            var e = h.size
            let j = k + 1
            if j < n {
                e = h.at[j] & ~1
            }
            let len = e -% a
            if a & 1 == 0 {
                if len >= need {
                    var got = len
                    h.at[k] = a | 1
                    if len > need {
                        if n < HEAP_BLOCKS {
                            // a boundary at j: blocks j.. one place up
                            var i = n
                            while i > j {
                                h.at[i] = h.at[i - 1]
                                i -= 1
                            }
                            h.at[i] = a +% need
                            h.n = n + 1
                            got = need
                        }
                    }
                    h.used = h.used +% got
                    if h.used > h.peak {
                        h.peak = h.used
                    }
                    return a | 1
                }
            }
            k = j
        }
    }
    h.fails +%= 1
    0
}

// Frees what alloc gave as off1 (free(NULL), 0, does nothing), merging it
// with free neighbours. false: no used block starts there.
pub fn free(h: &mut Heap, off1: u32) -> bool {
    if off1 == 0 {
        return true
    }
    let k = find(h, off1)
    if k >= HEAP_BLOCKS {
        return false
    }
    h.used = h.used -% size_of(h, k)
    h.at[k] = off1 & ~1
    let j = k + 1
    if j < h.n {
        if h.at[j % HEAP_BLOCKS] & 1 == 0 {
            close_at(h, j)
        }
    }
    if k > 0 {
        if h.at[k - 1] & 1 == 0 {
            close_at(h, k)
        }
    }
    true
}

// The size of the used block at offset off1 (alloc's offset plus one):
// what a realloc may copy; 0 for no such block.
pub fn block_size(h: &Heap, off1: u32) -> u32 { size_of(h, find(h, off1)) }

// The largest block a malloc could have now.
pub fn largest(h: &Heap) -> u32 {
    var best: u32 = 0
    var k: usize = 0
    while k < HEAP_BLOCKS {
        if h.at[k] & 1 == 0 && size_of(h, k) > best {
            best = size_of(h, k)
        }
        k += 1
    }
    best
}

// ---- counting semaphores (mutexes are semaphores of max 1) ---------------

pub const SEMS: usize = 24

// Semaphore i counts up to max[i] (0: the entry is free) and holds
// count[i], which never passes it.
pub struct Sems {
    pub max: [u32; SEMS],
    pub count: [u32; SEMS],
}

pub const NO_SEMS: Sems = Sems { max: [0; SEMS], count: [0; SEMS] }

// A semaphore counting from init up to max: its id, or 0 when all SEMS
// are in use (or init > max, or max is 0).
pub fn sem_new(t: &mut Sems, max: u32, init: u32) -> u32 {
    if max == 0 || init > max {
        return 0
    }
    var i: usize = 0
    while i < SEMS {
        if t.max[i] == 0 {
            t.max[i] = max
            t.count[i] = init
            return i as u32 + 1
        }
        i += 1
    }
    0
}

// An id's index: id - 1, SEMS or more for no semaphore's (each user tests
// the entry too).
fn sem_index(id: u32) -> usize { (id -% 1) as usize }

pub fn sem_free(t: &mut Sems, id: u32) {
    let i = sem_index(id)
    if i < SEMS {
        t.max[i] = 0
    }
}

// Takes one if there is one.
pub fn sem_try_take(t: &mut Sems, id: u32) -> bool {
    let i = sem_index(id)
    if i < SEMS {
        let c = t.count[i]
        if c != 0 {
            if t.max[i] != 0 {
                t.count[i] = c - 1
                return true
            }
        }
    }
    false
}

// Gives one back: false when the count is at its max already.
pub fn sem_give(t: &mut Sems, id: u32) -> bool {
    let i = sem_index(id)
    if i < SEMS {
        let c = t.count[i]
        if c < t.max[i] {
            t.count[i] = c + 1
            return true
        }
    }
    false
}

// ---- queues: a ring of fixed-size items in the blob heap ----------------

pub const QUEUES: usize = 8

// Queue i: its ring in the heap at off[i] - 1 (alloc's offset plus one;
// 0: the entry is free), len[i] slots of item[i] bytes (each at most
// 0xFFFF, so a slot's offset in the ring, below len * item, fits a u32),
// the oldest item in slot rd[i], the next send's slot wr[i], count[i]
// items.
pub struct Queues {
    pub off: [u32; QUEUES],
    pub item: [u32; QUEUES],
    pub len: [u32; QUEUES],
    pub rd: [u32; QUEUES],
    pub wr: [u32; QUEUES],
    pub count: [u32; QUEUES],
}

pub const NO_QUEUES: Queues = Queues { off: [0; QUEUES], item: [0; QUEUES], len: [0; QUEUES], rd: [0; QUEUES], wr: [0; QUEUES], count: [0; QUEUES] }

// A queue of len items of item bytes, its ring from h: its id, or 0 (no
// queue left, no room in the heap, or a size of 0).
pub fn queue_new(t: &mut Queues, h: &mut Heap, len: u32, item: u32) -> u32 {
    if len > 0xFFFF {
        return 0
    }
    if item > 0xFFFF {
        return 0
    }
    if len == 0 {
        return 0
    }
    if item == 0 {
        return 0
    }
    var i: usize = 0
    while i < QUEUES {
        if t.off[i] == 0 {
            let off = alloc(h, len * item)
            if off == 0 {
                return 0
            }
            t.off[i] = off
            t.item[i] = item
            t.len[i] = len
            t.rd[i] = 0
            t.wr[i] = 0
            t.count[i] = 0
            return i as u32 + 1
        }
        i += 1
    }
    0
}

// An id's index: id - 1, QUEUES or more for no queue's (each user tests
// the entry too).
fn queue_index(id: u32) -> usize { (id -% 1) as usize }

pub fn queue_free(t: &mut Queues, h: &mut Heap, id: u32) {
    let i = queue_index(id)
    if i < QUEUES {
        free(h, t.off[i])
        t.off[i] = 0
    }
}

// An item's bytes (0: no such queue).
pub fn queue_item(t: &Queues, id: u32) -> u32 {
    let i = queue_index(id)
    if i < QUEUES {
        if t.off[i] != 0 {
            return t.item[i]
        }
    }
    0
}

// The heap offset of the slot the next send writes (recv false) or the
// next receive reads (recv true), when there is one: a send needs room, a
// receive an item. queue_done then counts the item in or out.
pub fn queue_slot(t: &Queues, id: u32, recv: bool) -> Option<u32> {
    let i = queue_index(id)
    if i < QUEUES {
        let off = t.off[i]
        if off != 0 {
            if recv {
                if t.count[i] != 0 {
                    return Some((off - 1) +% t.rd[i] *% t.item[i])
                }
            } else if t.count[i] != t.len[i] {
                return Some((off - 1) +% t.wr[i] *% t.item[i])
            }
        }
    }
    None
}

// The slot a send to the front writes: the one before the oldest item,
// when there is room. queue_front_done counts it in.
pub fn queue_front_slot(t: &Queues, id: u32) -> Option<u32> {
    let i = queue_index(id)
    if i < QUEUES {
        let off = t.off[i]
        if off != 0 {
            if t.count[i] != t.len[i] {
                let rd = if t.rd[i] == 0 { t.len[i] } else { t.rd[i] }
                return Some((off - 1) +% (rd -% 1) *% t.item[i])
            }
        }
    }
    None
}

pub fn queue_front_done(t: &mut Queues, id: u32) {
    let i = queue_index(id)
    if i < QUEUES {
        if t.off[i] != 0 {
            if t.rd[i] == 0 {
                t.rd[i] = t.len[i]
            }
            t.rd[i] -%= 1
            t.count[i] +%= 1
        }
    }
}

// The items waiting in a queue (0: no such queue).
pub fn queue_count(t: &Queues, id: u32) -> u32 {
    let i = queue_index(id)
    if i < QUEUES {
        if t.off[i] != 0 {
            return t.count[i]
        }
    }
    0
}

// The item queue_slot gave was copied: counted out (recv) or in, its
// slot index one on, round the ring. The count stays within 0..=len: a
// queue_slot that found an item or room comes first.
pub fn queue_done(t: &mut Queues, id: u32, recv: bool) {
    let i = queue_index(id)
    if i < QUEUES {
        if t.off[i] != 0 {
            if recv {
                t.rd[i] +%= 1
                if t.rd[i] == t.len[i] {
                    t.rd[i] = 0
                }
                t.count[i] -%= 1
            } else {
                t.wr[i] +%= 1
                if t.wr[i] == t.len[i] {
                    t.wr[i] = 0
                }
                t.count[i] +%= 1
            }
        }
    }
}

// ---- event groups: 24 bits a group (FreeRTOS's), the Wi-Fi driver's -------

pub const GROUPS: usize = 4

pub struct Groups {
    pub used: [bool; GROUPS],
    pub bits: [u32; GROUPS],
}

pub const NO_GROUPS: Groups = Groups { used: [false; GROUPS], bits: [0; GROUPS] }

const GROUP_BITS: u32 = 0x00FF_FFFF

pub fn group_new(t: &mut Groups) -> u32 {
    var i: usize = 0
    while i < GROUPS {
        if !t.used[i] {
            t.used[i] = true
            t.bits[i] = 0
            return i as u32 + 1
        }
        i += 1
    }
    0
}

fn group_ok(t: &Groups, id: u32) -> bool { id >= 1 && id <= GROUPS as u32 && t.used[id as usize - 1] }

pub fn group_free(t: &mut Groups, id: u32) {
    if group_ok(t, id) {
        t.used[id as usize - 1] = false
    }
}

// The group's bits after or-ing `set` in and clearing `clear` (each cut
// to the 24 a group has); 0 for no such group.
pub fn group_change(t: &mut Groups, id: u32, set: u32, clear: u32) -> u32 {
    if !group_ok(t, id) {
        return 0
    }
    let i = id as usize - 1
    t.bits[i] = (t.bits[i] | (set & GROUP_BITS)) & ~(clear & GROUP_BITS)
    t.bits[i]
}

// A wait for `want` (all of them, or any) is met: the bits it saw, which
// are cleared when `clear`; None while it is not met.
pub fn group_take(t: &mut Groups, id: u32, want: u32, all: bool, clear: bool) -> Option<u32> {
    if !group_ok(t, id) {
        return Some(0)
    }
    let i = id as usize - 1
    let have = t.bits[i]
    let w = want & GROUP_BITS
    let met = if all { have & w == w } else { have & w != 0 }
    if !met {
        return None
    }
    if clear {
        t.bits[i] = have & ~w
    }
    Some(have)
}

// ---- threads: what each blob task waits for ------------------------------

pub const THREADS: usize = 4

// What a thread is blocked on: nothing, a semaphore, a queue's room
// (send) or items (recv), an event group's bits, or only its timeout
// (a delay).
pub const W_NONE: u8 = 0
pub const W_SEM: u8 = 1
pub const W_SEND: u8 = 2
pub const W_RECV: u8 = 3
pub const W_GROUP: u8 = 4
pub const W_DELAY: u8 = 5

// Thread i, while bit i of used is set: its priority, what it is blocked
// on (kind[i], on[i]: the semaphore's or queue's id), and when kind[i]'s
// wait times out (until[i], in the clock's ticks, when bit i of timed is
// set).
pub struct Threads {
    pub used: u32,
    pub timed: u32,
    pub prio: [u32; THREADS],
    pub kind: [u8; THREADS],
    pub on: [u32; THREADS],
    pub until: [u32; THREADS],
}

pub const NO_THREADS: Threads = Threads { used: 0, timed: 0, prio: [0; THREADS], kind: [0; THREADS], on: [0; THREADS], until: [0; THREADS] }

// A thread: its id, or 0 when THREADS run already.
pub fn thread_new(t: &mut Threads, prio: u32) -> u32 {
    var i: usize = 0
    while i < THREADS {
        if t.used & 1 << i == 0 {
            t.used |= 1 << i
            t.prio[i] = prio
            t.kind[i] = W_NONE
            return i as u32 + 1
        }
        i += 1
    }
    0
}

pub fn thread_end(t: &mut Threads, id: u32) {
    t.used &= ~(1 << ((id -% 1) & 31))
}

// Thread id blocks on (kind, on), until tick until when timed.
pub fn wait_on(t: &mut Threads, id: u32, kind: u8, on: u32, timed: bool, until: u32) {
    let i = (id -% 1) as usize
    if i < THREADS {
        t.kind[i] = kind
        t.on[i] = on
        t.until[i] = until
        if timed { t.timed |= 1 << i } else { t.timed &= ~(1 << i) }
    }
}

// The threads blocked on (kind, on), a bit each (bit id - 1), no longer
// waiting: the caller wakes them, and each tests its condition again.
pub fn waiters(t: &mut Threads, kind: u8, on: u32) -> u32 {
    var bits: u32 = 0
    var i: usize = 0
    while i < THREADS {
        if t.used & 1 << i != 0 && t.kind[i] == kind && t.on[i] == on {
            t.kind[i] = W_NONE
            bits |= 1 << i
        }
        i += 1
    }
    bits
}

// Threads whose timed wait has passed at tick now stop waiting: their
// bits.
pub fn timeouts(t: &mut Threads, now: u32) -> u32 {
    var bits: u32 = 0
    var i: usize = 0
    while i < THREADS {
        if t.used & t.timed & 1 << i != 0 && t.kind[i] != W_NONE && passed(now, t.until[i]) {
            t.kind[i] = W_NONE
            bits |= 1 << i
        }
        i += 1
    }
    bits
}

// The ticks from now to the earliest timed wait's end, or none (the
// largest u32) when no thread waits with a timeout.
pub fn next_timeout(t: &Threads, now: u32) -> u32 {
    var left: u32 = 0xFFFF_FFFF
    var i: usize = 0
    while i < THREADS {
        if t.used & t.timed & 1 << i != 0 && t.kind[i] != W_NONE && t.until[i] -% now < left {
            left = t.until[i] -% now
        }
        i += 1
    }
    left
}

// Of the threads in bits, the one of the highest priority (the
// controller's numbers: higher runs first, the lower id of equals): its
// id, 0 for none.
pub fn highest(t: &Threads, bits: u32) -> u32 {
    var best: usize = THREADS
    var i: usize = 0
    while i < THREADS {
        if bits & 1 << i != 0 {
            if best >= THREADS {
                best = i
            } else if t.prio[i] > t.prio[best] {
                best = i
            }
        }
        i += 1
    }
    if best == THREADS { 0 } else { best as u32 + 1 }
}

// Has tick `until` come at tick `now`? (the clock wraps: within half its
// range)
pub fn passed(now: u32, until: u32) -> bool { (now -% until) < 0x8000_0000 }

// ---- the rest of the table -------------------------------------------------

// The controller's low-power clock (docs/blob_osi.md §5): the main
// crystal divided to 1 MHz, as ESP-IDF selects it without a 32 kHz
// crystal; a cycle is 2 half-microseconds. LP_US is one cycle in
// microseconds with LP_FRAC fraction bits (RTC_CLK_CAL_FRACT).
pub const LP_FRAC: u32 = 19
pub const LP_US: u32 = 1 << 19

// Low-power cycles to half-microseconds, carrying the fraction in corr:
// the result in the low word, the new corr in the high word (bt.c's
// btdm_lpcycles_2_hus: (corr + LP_US * cycles * 2) >> LP_FRAC and what is
// left). LP_US is exactly 1 << LP_FRAC (a cycle is one microsecond), so
// the product is a shift and the sum stays below 2^53.
pub fn lp_to_hus(cycles: u32, corr: u32) -> u64 {
    let c = corr as u64 +% ((cycles as u64) << (LP_FRAC + 1))
    (c & (LP_US as u64 - 1)) << 32 | c >> LP_FRAC & 0xFFFF_FFFF
}

// Half-microseconds to low-power cycles (btdm_hus_2_lpcycles:
// ((hus << LP_FRAC) / LP_US) >> 1, which is hus >> 1 at this LP_US).
pub fn hus_to_lp(hus: u32) -> u32 { hus >> 1 }

// xorshift32 (Marsaglia 2003): the controller's rand; a seed of 0 is
// made 1, which the generator needs.
pub fn rand_next(state: u32) -> u32 {
    var x = if state == 0 { 1 } else { state }
    x ^= x << 13
    x ^= x >> 17
    x ^= x << 5
    x
}

// The station's MAC address from the factory eFuse words (sys0: its low
// 32 bits, sys1: the high 16), most significant byte first, as ESP-IDF's
// esp_efuse_mac_get_default gives it.
pub fn mac_of(sys0: u32, sys1: u32, mac: &mut [u8]) {
    if mac.len() < 6 {
        return
    }
    let v = (sys1 as u64) << 32 | sys0 as u64
    var i: usize = 0
    while i < 6 {
        if i < mac.len() {
            mac[i] = (v >> (40 - 8 * i as u32)) as u8
        }
        i += 1
    }
}
