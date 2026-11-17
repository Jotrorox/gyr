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

pub struct Block {
    pub off: u32,
    pub size: u32,
    pub used: bool,
}

const NO_BLOCK: Block = Block { off: 0, size: 0, used: false }

// The blocks in the order of their offsets, covering [0, size) without a
// gap; used and peak in bytes, fails the allocations refused.
pub struct Heap {
    pub blocks: [Block; HEAP_BLOCKS],
    pub n: usize,
    pub size: u32,
    pub used: u32,
    pub peak: u32,
    pub fails: u32,
}

pub const EMPTY_HEAP: Heap = Heap { blocks: [NO_BLOCK; HEAP_BLOCKS], n: 0, size: 0, used: 0, peak: 0, fails: 0 }

// The heap of size bytes, all of it free.
pub fn heap_init(h: &mut Heap, size: u32) {
    h.size = size - size % HEAP_ALIGN
    h.n = 1
    h.blocks[0] = Block { off: 0, size: h.size, used: false }
    h.used = 0
    h.peak = 0
    h.fails = 0
}

fn round(size: u32) -> u32 {
    if size == 0 { HEAP_ALIGN } else { (size + HEAP_ALIGN - 1) / HEAP_ALIGN * HEAP_ALIGN }
}

// Moves blocks k.. one place up (room at k) or down (block k gone).
fn open_at(h: &mut Heap, k: usize) {
    var i = h.n
    while i > k {
        h.blocks[i] = h.blocks[i - 1]
        i -= 1
    }
    h.n += 1
}

fn close_at(h: &mut Heap, k: usize) {
    var i = k
    while i + 1 < h.n {
        h.blocks[i] = h.blocks[i + 1]
        i += 1
    }
    h.n -= 1
}

// size bytes: their offset plus one, or 0 when no free block is large
// enough (malloc's NULL).
pub fn alloc(h: &mut Heap, size: u32) -> u32 {
    if size > h.size {
        h.fails += 1
        return 0
    }
    let need = round(size)
    var k: usize = 0
    while k < h.n {
        if !h.blocks[k].used && h.blocks[k].size >= need {
            if h.blocks[k].size > need && h.n < HEAP_BLOCKS {
                open_at(h, k + 1)
                h.blocks[k + 1] = Block { off: h.blocks[k].off + need, size: h.blocks[k].size - need, used: false }
                h.blocks[k].size = need
            }
            h.blocks[k].used = true
            h.used += h.blocks[k].size
            if h.used > h.peak {
                h.peak = h.used
            }
            return h.blocks[k].off + 1
        }
        k += 1
    }
    h.fails += 1
    0
}

// Frees what alloc gave as off1 (free(NULL), 0, does nothing), merging it
// with free neighbours. false: no block starts there, or it is free.
pub fn free(h: &mut Heap, off1: u32) -> bool {
    if off1 == 0 {
        return true
    }
    var k: usize = 0
    while k < h.n && h.blocks[k].off != off1 - 1 {
        k += 1
    }
    if k == h.n || !h.blocks[k].used {
        return false
    }
    h.blocks[k].used = false
    h.used -= h.blocks[k].size
    if k + 1 < h.n && !h.blocks[k + 1].used {
        h.blocks[k].size += h.blocks[k + 1].size
        close_at(h, k + 1)
    }
    if k > 0 && !h.blocks[k - 1].used {
        h.blocks[k - 1].size += h.blocks[k].size
        close_at(h, k)
    }
    true
}

// The largest block a malloc could have now.
// The size of the used block at offset off1 (alloc's offset plus one):
// what a realloc may copy; 0 for no such block.
pub fn block_size(h: &Heap, off1: u32) -> u32 {
    var i: usize = 0
    while i < h.n {
        if h.blocks[i].used && h.blocks[i].off + 1 == off1 {
            return h.blocks[i].size
        }
        i += 1
    }
    0
}

pub fn largest(h: &Heap) -> u32 {
    var best: u32 = 0
    var k: usize = 0
    while k < h.n {
        if !h.blocks[k].used && h.blocks[k].size > best {
            best = h.blocks[k].size
        }
        k += 1
    }
    best
}

// ---- counting semaphores (mutexes are semaphores of max 1) ---------------

pub const SEMS: usize = 24

pub struct Sem {
    pub used: bool,
    pub count: u32,
    pub max: u32,
}

pub struct Sems {
    pub s: [Sem; SEMS],
}

pub const NO_SEMS: Sems = Sems { s: [Sem { used: false, count: 0, max: 0 }; SEMS] }

// A semaphore counting from init up to max: its id, or 0 when all SEMS
// are in use (or init > max, or max is 0).
pub fn sem_new(t: &mut Sems, max: u32, init: u32) -> u32 {
    if max == 0 || init > max {
        return 0
    }
    var i: usize = 0
    while i < SEMS {
        if !t.s[i].used {
            t.s[i] = Sem { used: true, count: init, max: max }
            return i as u32 + 1
        }
        i += 1
    }
    0
}

fn sem_ok(t: &Sems, id: u32) -> bool { id >= 1 && id <= SEMS as u32 && t.s[id as usize - 1].used }

pub fn sem_free(t: &mut Sems, id: u32) {
    if sem_ok(t, id) {
        t.s[id as usize - 1].used = false
    }
}

// Takes one if there is one.
pub fn sem_try_take(t: &mut Sems, id: u32) -> bool {
    if !sem_ok(t, id) || t.s[id as usize - 1].count == 0 {
        return false
    }
    t.s[id as usize - 1].count -= 1
    true
}

// Gives one back: false when the count is at its max already.
pub fn sem_give(t: &mut Sems, id: u32) -> bool {
    if !sem_ok(t, id) || t.s[id as usize - 1].count == t.s[id as usize - 1].max {
        return false
    }
    t.s[id as usize - 1].count += 1
    true
}

// ---- queues: a ring of fixed-size items in the blob heap ----------------

pub const QUEUES: usize = 8

pub struct Queue {
    pub used: bool,
    pub off: u32,      // its ring in the heap: offset plus one (alloc's)
    pub item: u32,
    pub len: u32,
    pub head: u32,
    pub count: u32,
}

pub struct Queues {
    pub q: [Queue; QUEUES],
}

pub const NO_QUEUES: Queues = Queues { q: [Queue { used: false, off: 0, item: 0, len: 0, head: 0, count: 0 }; QUEUES] }

// A queue of len items of item bytes, its ring from h: its id, or 0 (no
// queue left, no room in the heap, or a size of 0).
pub fn queue_new(t: &mut Queues, h: &mut Heap, len: u32, item: u32) -> u32 {
    if len == 0 || item == 0 || len > 0xFFFF || item > 0xFFFF {
        return 0
    }
    var i: usize = 0
    while i < QUEUES {
        if !t.q[i].used {
            let off = alloc(h, len * item)
            if off == 0 {
                return 0
            }
            t.q[i] = Queue { used: true, off: off, item: item, len: len, head: 0, count: 0 }
            return i as u32 + 1
        }
        i += 1
    }
    0
}

fn queue_ok(t: &Queues, id: u32) -> bool { id >= 1 && id <= QUEUES as u32 && t.q[id as usize - 1].used }

pub fn queue_free(t: &mut Queues, h: &mut Heap, id: u32) {
    if queue_ok(t, id) {
        free(h, t.q[id as usize - 1].off)
        t.q[id as usize - 1].used = false
    }
}

// An item's bytes (0: no such queue).
pub fn queue_item(t: &Queues, id: u32) -> u32 {
    if queue_ok(t, id) { t.q[id as usize - 1].item } else { 0 }
}

// The heap offset of the slot the next send writes (recv false) or the
// next receive reads (recv true), when there is one: a send needs room, a
// receive an item. queue_done then counts the item in or out.
pub fn queue_slot(t: &Queues, id: u32, recv: bool) -> Option<u32> {
    if !queue_ok(t, id) {
        return None
    }
    let q = t.q[id as usize - 1]
    if recv {
        if q.count == 0 { None } else { Some(q.off - 1 + q.head * q.item) }
    } else if q.count == q.len {
        None
    } else {
        Some(q.off - 1 + (q.head + q.count) % q.len * q.item)
    }
}

// The slot a send to the front writes: the one before the oldest item,
// when there is room. queue_front_done counts it in.
pub fn queue_front_slot(t: &Queues, id: u32) -> Option<u32> {
    if !queue_ok(t, id) {
        return None
    }
    let q = t.q[id as usize - 1]
    if q.count == q.len { None } else { Some(q.off - 1 + (q.head + q.len - 1) % q.len * q.item) }
}

pub fn queue_front_done(t: &mut Queues, id: u32) {
    if queue_ok(t, id) {
        let i = id as usize - 1
        t.q[i].head = (t.q[i].head + t.q[i].len - 1) % t.q[i].len
        t.q[i].count += 1
    }
}

// The items waiting in a queue (0: no such queue).
pub fn queue_count(t: &Queues, id: u32) -> u32 {
    if queue_ok(t, id) { t.q[id as usize - 1].count } else { 0 }
}

pub fn queue_done(t: &mut Queues, id: u32, recv: bool) {
    if !queue_ok(t, id) {
        return
    }
    let i = id as usize - 1
    if recv {
        t.q[i].head = (t.q[i].head + 1) % t.q[i].len
        t.q[i].count -= 1
    } else {
        t.q[i].count += 1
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

pub struct Thread {
    pub used: bool,
    pub prio: u32,
    pub kind: u8,
    pub on: u32,       // the semaphore's or queue's id
    pub timed: bool,   // until counts: a wait with a timeout
    pub until: u32,    // when the timeout ends, in the clock's ticks
}

pub struct Threads {
    pub t: [Thread; THREADS],
}

pub const NO_THREADS: Threads = Threads { t: [Thread { used: false, prio: 0, kind: 0, on: 0, timed: false, until: 0 }; THREADS] }

// A thread: its id, or 0 when THREADS run already.
pub fn thread_new(t: &mut Threads, prio: u32) -> u32 {
    var i: usize = 0
    while i < THREADS {
        if !t.t[i].used {
            t.t[i] = Thread { used: true, prio: prio, kind: W_NONE, on: 0, timed: false, until: 0 }
            return i as u32 + 1
        }
        i += 1
    }
    0
}

pub fn thread_end(t: &mut Threads, id: u32) {
    if id >= 1 && id <= THREADS as u32 {
        t.t[id as usize - 1].used = false
    }
}

// Thread id blocks on (kind, on), until tick until when timed.
pub fn wait_on(t: &mut Threads, id: u32, kind: u8, on: u32, timed: bool, until: u32) {
    if id >= 1 && id <= THREADS as u32 {
        let i = id as usize - 1
        t.t[i].kind = kind
        t.t[i].on = on
        t.t[i].timed = timed
        t.t[i].until = until
    }
}

// The threads blocked on (kind, on), a bit each (bit id - 1), no longer
// waiting: the caller wakes them, and each tests its condition again.
pub fn waiters(t: &mut Threads, kind: u8, on: u32) -> u32 {
    var bits: u32 = 0
    var i: usize = 0
    while i < THREADS {
        if t.t[i].used && t.t[i].kind == kind && t.t[i].on == on {
            t.t[i].kind = W_NONE
            bits |= 1 << i
        }
        i += 1
    }
    bits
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
// btdm_lpcycles_2_hus).
pub fn lp_to_hus(cycles: u32, corr: u32) -> u64 {
    let c = corr as u64 + LP_US as u64 * cycles as u64 * 2
    let res = c >> LP_FRAC
    let left = c - (res << LP_FRAC)
    (left << 32) | (res & 0xFFFF_FFFF)
}

pub fn hus_to_lp(hus: u32) -> u32 { (((hus as u64) << LP_FRAC) / LP_US as u64 >> 1) as u32 }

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
    mac[0] = (sys1 >> 8) as u8
    mac[1] = sys1 as u8
    mac[2] = (sys0 >> 24) as u8
    mac[3] = (sys0 >> 16) as u8
    mac[4] = (sys0 >> 8) as u8
    mac[5] = sys0 as u8
}
