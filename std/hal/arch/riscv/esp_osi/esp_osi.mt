// The blob OS layer (docs/blob_osi.md): the operating system Espressif's
// BLE controller and Wi-Fi driver expect (docs/wifi.md §3.1), over the
// executor (either: it waits on flags, docs/blob_osi.md §4). The controller
// (vendor/esp32c3/libbtdm_app.a) is handed a table of function pointers,
// struct osi_funcs_t, and does everything an OS does for it through that
// table: tasks, semaphores, mutexes, queues, interrupts, malloc and free,
// critical sections, random numbers. The table and its adapters are the
// C half, c/esp_osi.c (libesp_osi.a), which turns each pointer into a
// number and calls a #[c_callback] fn here by its name: the unresolved
// symbols of the link are exactly these fns (test/blob_osi/), and each
// keeps its state in objects.mt's tables.
//
// A blob task is a C function that never returns and blocks inside the
// calls it makes. task_create gives it a stack in the blob heap and a
// thread id; run(), one Mote task on the executor, is the reserved
// loop that serves every blob thread: it resumes each runnable thread
// (esp_osi_resume), highest priority first, until it blocks, then waits
// on the executor for a wake-up (a give, a send or a receive that a
// blocked thread waits for, or a new thread) or the earliest timeout. A
// callback that must block calls esp_osi_block, which returns when run()
// resumes the thread, and tests its condition again. Outside a blob
// thread (Mote calling into the controller) nothing can block: a wait that
// would gives up at once, as a timeout of 0 does.
//
// The program spawns run() once, before or after the controller is
// initialised. The heap is [c] blob_heap of mote.toml, which exists for
// the controller alone and which mote size prints on its own line.
//
// The part's facts (where its eFuse keeps the MAC address) are
// hal.devices.esp32c3's osi.mt; the C6's blob has the same OSI shape and
// differs in the archives a project names and in that file.

use exec.event
use hal.arch.riscv.esp_osi.objects as o
use hal.cpu
use hal.devices.esp32c3 as part
use hal.timer.tick

// What the C half gives Mote (c/esp_osi.c). #[c_leaf]: the function calls
// no callback on the stack it is called on (docs/cabi.md §7). The two
// switches are leaves in that sense too: they push one frame of 64 bytes
// (switch.S) and go to another stack, where the controller's code and the
// callbacks it calls run (a blob thread's stack in the heap, the size the
// controller asks task_create for; mote stack does not see into it).
extern "C" {
    // the running blob thread's id; 0 outside every thread
    #[c_leaf]
    #[stack_bound(16)]
    fn esp_osi_thread() -> u32
    // from a callback on a blob thread: back to run(), which resumed it
    #[c_leaf]
    #[stack_bound(80)]
    fn esp_osi_block()
    // runs thread id until it blocks (1), yields (2) or ends (0)
    #[c_leaf]
    #[stack_bound(96)]
    fn esp_osi_resume(id: u32) -> u32
    // the handler the controller gave for interrupt slot k, in the ISR:
    // the controller's code, which the C half calls (docs/blob_osi.md §4.3)
    #[stack_bound(1024)]
    #[isr_safe]
    fn esp_osi_isr(slot: u32)
    // the [c] blob_heap's size
    #[c_leaf]
    #[stack_bound(16)]
    fn esp_osi_heap_size() -> u32
    // btdm_osi_funcs_register with the table: 0, or the controller's refusal
    #[stack_bound(512)]
    fn esp_osi_register() -> i32
}

// The mask ROM's (esp32c3.rom.ld): the CPU clock in MHz that its
// ets_delay_us counts by, the OS table's delay. It holds the crystal's 40
// until set, as ESP-IDF's startup sets it to the CPU clock
// (ets_update_cpu_frequency in esp_clk's init); hal's clock_init does not.
extern "C" {
    #[c_leaf]
    #[stack_bound(16)]
    fn ets_update_cpu_frequency(mhz: u32)
}

// A wait without end (OSI_FUNCS_TIME_BLOCKING).
const FOREVER: u32 = 0xFFFF_FFFF

static var HEAP: o.Heap = o.EMPTY_HEAP
static var SEMS: o.Sems = o.NO_SEMS
static var QUEUES: o.Queues = o.NO_QUEUES
static var THREADS: o.Threads = o.NO_THREADS
static var GROUPS: o.Groups = o.NO_GROUPS

// The threads to resume, a bit each (bit id - 1), and run()'s wake-up: a
// flag, so the layer runs on either executor (a store wakes the task that
// waits on it, docs/async.md §9).
static var RUNNABLE: u32 = 0
static WAKE: Atomic<bool> = Atomic.new(false)

// Interrupts: each of the controller's slots, its source plus one (0:
// free) in bits 0..7 and bit 8 set while it is enabled. Atomics: the ISRs
// read them.
const INTRS: usize = 4
const INTR_ON: u32 = 0x100
static INTR0: Atomic<u32> = Atomic.new(0)
static INTR1: Atomic<u32> = Atomic.new(0)
static INTR2: Atomic<u32> = Atomic.new(0)
static INTR3: Atomic<u32> = Atomic.new(0)

#[isr_safe]
fn intr(k: usize) -> &Atomic<u32> {
    match k {
        0 => &INTR0,
        1 => &INTR1,
        2 => &INTR2,
        _ => &INTR3,
    }
}

// Critical sections nest (the controller's global_intr_disable/restore
// and the PHY's phy_enter/exit_critical): the outermost mask's state.
static var MASK_DEPTH: u32 = 0
static var MASK_STATE: u8 = 0

static var RNG: u32 = 0x2545_F491

// ---- sections -----------------------------------------------------------------

#[c_callback]
fn mote_osi_mask() {
    let m = cpu.mask()
    if MASK_DEPTH == 0 {
        MASK_STATE = m
    }
    MASK_DEPTH +%= 1      // the nesting is a handful deep
}

#[c_callback]
fn mote_osi_unmask() {
    if MASK_DEPTH == 0 {
        return
    }
    MASK_DEPTH -%= 1      // not 0: tested above
    if MASK_DEPTH == 0 {
        cpu.unmask(MASK_STATE)
    }
}

// ---- the heap -------------------------------------------------------------------

#[c_callback]
fn mote_osi_alloc(size: u32) -> u32 {
    mote_osi_mask()
    if HEAP.n == 0 {
        o.heap_init(&mut HEAP, esp_osi_heap_size())
    }
    let off = o.alloc(&mut HEAP, size)
    mote_osi_unmask()
    off
}

#[c_callback]
fn mote_osi_free(off: u32) {
    mote_osi_mask()
    o.free(&mut HEAP, off)
    mote_osi_unmask()
}

// What the blob heap holds now, at most, and how often it said no.
pub fn heap_used() -> u32 { HEAP.used }
pub fn heap_peak() -> u32 { HEAP.peak }
pub fn heap_fails() -> u32 { HEAP.fails }

// ---- waiting ----------------------------------------------------------------------

fn deadline(ms: u32) -> u32 {
    if ms == FOREVER { 0 } else { event.now() +% ms *% 1000 }
}

fn wake(bits: u32) {
    if bits != 0 {
        mote_osi_mask()
        RUNNABLE |= bits
        mote_osi_unmask()
        WAKE.store(true)
    }
}

// The calling thread blocks on (kind, on) until woken or until `until`;
// false when it cannot block (outside a thread, a timeout of 0, or the
// timeout has passed). Called with interrupts masked: unmasks.
fn block(kind: u8, on: u32, ms: u32, until: u32) -> bool {
    let me = esp_osi_thread()
    if ms == 0 || me == 0 || (ms != FOREVER && o.passed(event.now(), until)) {
        mote_osi_unmask()
        return false
    }
    o.wait_on(&mut THREADS, me, kind, on, ms != FOREVER, until)
    mote_osi_unmask()
    esp_osi_block()
    true
}

// ---- semaphores and mutexes --------------------------------------------------------

#[c_callback]
pub fn mote_osi_sem_new(max: u32, init: u32) -> u32 {
    mote_osi_mask()
    let id = o.sem_new(&mut SEMS, max, init)
    mote_osi_unmask()
    id
}

#[c_callback]
fn mote_osi_sem_free(id: u32) {
    mote_osi_mask()
    o.sem_free(&mut SEMS, id)
    mote_osi_unmask()
}

// 1: taken; 0: not within ms milliseconds.
#[c_callback]
pub fn mote_osi_sem_take(id: u32, ms: u32) -> i32 {
    let until = deadline(ms)
    loop {
        mote_osi_mask()
        if o.sem_try_take(&mut SEMS, id) {
            mote_osi_unmask()
            return 1
        }
        if !block(o.W_SEM, id, ms, until) {
            return 0
        }
    }
}

// 1: given; 0: the count was at its max. In an ISR too.
#[c_callback]
pub fn mote_osi_sem_give(id: u32) -> i32 {
    mote_osi_mask()
    let ok = o.sem_give(&mut SEMS, id)
    let bits = if ok { o.waiters(&mut THREADS, o.W_SEM, id) } else { 0 }
    mote_osi_unmask()
    wake(bits)
    if ok { 1 } else { 0 }
}

// ---- queues ---------------------------------------------------------------------------

#[c_callback]
fn mote_osi_queue_new(len: u32, item: u32) -> u32 {
    mote_osi_mask()
    if HEAP.n == 0 {
        o.heap_init(&mut HEAP, esp_osi_heap_size())
    }
    let id = o.queue_new(&mut QUEUES, &mut HEAP, len, item)
    mote_osi_unmask()
    id
}

#[c_callback]
fn mote_osi_queue_free(id: u32) {
    mote_osi_mask()
    o.queue_free(&mut QUEUES, &mut HEAP, id)
    mote_osi_unmask()
}

#[c_callback]
fn mote_osi_queue_item(id: u32) -> u32 { o.queue_item(&QUEUES, id) }

// The heap offset of the slot a send (recv 0) writes or a receive reads,
// waiting up to ms for room or an item: given with interrupts masked, for
// the C half's copy and mote_osi_queue_done; -1 (unmasked) when none came.
#[c_callback]
fn mote_osi_queue_slot(id: u32, recv: u32, ms: u32) -> i32 {
    let until = deadline(ms)
    loop {
        mote_osi_mask()
        if let Some(off) = o.queue_slot(&QUEUES, id, recv != 0) {
            return off as i32
        }
        if !block(if recv != 0 { o.W_RECV } else { o.W_SEND }, id, ms, until) {
            return -1
        }
    }
}

// The item is copied: counted in or out, the other side's waiters woken,
// interrupts unmasked.
#[c_callback]
fn mote_osi_queue_done(id: u32, recv: u32) {
    o.queue_done(&mut QUEUES, id, recv != 0)
    let bits = o.waiters(&mut THREADS, if recv != 0 { o.W_SEND } else { o.W_RECV }, id)
    mote_osi_unmask()
    wake(bits)
}

// ---- threads ----------------------------------------------------------------------------

#[c_callback]
fn mote_osi_task_new(prio: u32) -> u32 {
    mote_osi_mask()
    let id = o.thread_new(&mut THREADS, prio)
    mote_osi_unmask()
    if id != 0 {
        wake(1 << ((id - 1) & 31))
    }
    id
}

#[c_callback]
fn mote_osi_task_end(id: u32) {
    mote_osi_mask()
    o.thread_end(&mut THREADS, id)
    RUNNABLE &= ~(1 << ((id -% 1) & 31))
    mote_osi_unmask()
}

// The runnable thread of the highest priority, taken off RUNNABLE; 0:
// none.
fn next_runnable() -> u32 {
    mote_osi_mask()
    let best = o.highest(&THREADS, RUNNABLE)
    RUNNABLE &= ~(1 << ((best -% 1) & 31))
    mote_osi_unmask()
    best
}

// Threads whose timeout has passed become runnable (each finds its wait
// timed out); the ticks to the earliest timeout still to come, or
// FOREVER.
fn timeouts() -> u32 {
    let now = event.now()
    mote_osi_mask()
    let bits = o.timeouts(&mut THREADS, now)
    let left = if bits != 0 { 0 } else { o.next_timeout(&THREADS, now) }
    RUNNABLE |= bits
    mote_osi_unmask()
    left
}

// The reserved loop: spawn once. Runs the controller's threads, each
// until it blocks, and sleeps on the executor while none can run.
pub async fn run() -> never {
    loop {
        var id = next_runnable()
        while id != 0 {
            if esp_osi_resume(id) == 2 {
                // a yield: runnable again, after the others had their turn
                wake(1 << ((id - 1) & 31))
            }
            id = next_runnable()
        }
        let left = timeouts()
        if left == 0 || RUNNABLE != 0 {
            // a yield: polled again in the next round
            event.wake()
            await event.pending()
        } else if left == FOREVER {
            await WAKE.wait()
        } else {
            // a wake-up or the earliest timeout, whichever comes first: on
            // the full executor a deadline in its timer queue, on the micro
            // executor a look at each tick
            let until = event.now() +% left
            while !WAKE.swap(false) && !o.passed(event.now(), until) {
                if event.exec_full() { event.schedule(until) } else { tick.wanted() }
                await event.pending()
            }
        }
    }
}

// Hands the controller its OS table (btdm_osi_funcs_register): 0, or its
// refusal (the table's magic or version is not the one it was built for).
// The ROM's ets_delay_us, an entry of the table, is told the CPU clock
// first, so its microseconds are DEVICE.clock's.
pub fn register() -> i32 {
    ets_update_cpu_frequency((DEVICE.clock / 1.hz() / 1_000_000) as u32)
    esp_osi_register()
}

// ---- interrupts ---------------------------------------------------------------------------

// A slot for interrupt source `source` (an ETS_*_INTR_SOURCE, the
// manifest's VECTORS[1 + source]), or -1. The ISRs (esp_osi.isr) are bound
// from startup; a slot's handler runs while the controller has it enabled.
#[c_callback]
fn mote_osi_intr_alloc(source: u32) -> i32 {
    var k: usize = 0
    while k < INTRS {
        if intr(k).load() == 0 {
            intr(k).store((source & 0xFF) + 1)
            return k as i32
        }
        k += 1
    }
    -1
}

#[c_callback]
fn mote_osi_intr_enable(slot: u32, on: u32) {
    if (slot as usize) < INTRS {
        let v = intr(slot as usize).load()
        if v != 0 {
            intr(slot as usize).store(if on != 0 { v | INTR_ON } else { v & 0xFF })
        }
    }
}

// An interrupt of source `source` came: the controller's handler for it.
// The ISRs are hal.arch.riscv.esp_osi.isr's, which hal.arch.riscv.esp_ble
// uses: a program that links the controller without starting it (a size
// measurement) needs no interrupt.
#[isr_safe]
pub fn interrupt(source: u32) {
    var k: usize = 0
    while k < INTRS {
        if intr(k).load() == ((source & 0xFF) + 1) | INTR_ON {
            esp_osi_isr(k as u32)
        }
        k += 1
    }
}

// ---- the rest -------------------------------------------------------------------------------

#[c_callback]
fn mote_osi_read_mac(mac: &mut [u8]) -> i32 {
    o.mac_of(part.EFUSE_RD_MAC_SPI_SYS_0, part.EFUSE_RD_MAC_SPI_SYS_1, mac)
    0
}

#[c_callback]
fn mote_osi_srand(seed: u32) { RNG = seed }

#[c_callback]
fn mote_osi_rand() -> i32 {
    RNG = o.rand_next(RNG)
    (RNG & 0x7FFF_FFFF) as i32
}

#[c_callback]
fn mote_osi_lp_to_hus(cycles: u32, corr: u32) -> u64 { o.lp_to_hus(cycles, corr) }

#[c_callback]
fn mote_osi_hus_to_lp(hus: u32) -> u32 { o.hus_to_lp(hus) }

// ---- what only the Wi-Fi driver's table asks for (docs/wifi.md §3.1) ----------------

// A recursive mutex is a semaphore of max 1 with an owner and a depth:
// the thread holding it (its id plus one; 1 outside every thread) takes
// it again without waiting, and gives it back when the depth is 0.
static var OWNER: [u8; o.SEMS] = [0; o.SEMS]
static var DEPTH: [u8; o.SEMS] = [0; o.SEMS]

#[c_callback]
fn mote_osi_rmutex_take(id: u32, ms: u32) -> i32 {
    if id == 0 || id > o.SEMS as u32 {
        return 0
    }
    let k = id as usize - 1
    let me = esp_osi_thread() as u8 + 1
    if DEPTH[k] != 0 && OWNER[k] == me {
        DEPTH[k] +%= 1
        return 1
    }
    if mote_osi_sem_take(id, ms) != 1 {
        return 0
    }
    OWNER[k] = me
    DEPTH[k] = 1
    1
}

// 1: given (or one level fewer); 0: not this thread's.
#[c_callback]
fn mote_osi_rmutex_give(id: u32) -> i32 {
    if id == 0 || id > o.SEMS as u32 {
        return 0
    }
    let k = id as usize - 1
    if DEPTH[k] == 0 || OWNER[k] != esp_osi_thread() as u8 + 1 {
        return 0
    }
    DEPTH[k] -= 1
    if DEPTH[k] != 0 {
        return 1
    }
    OWNER[k] = 0
    mote_osi_sem_give(id)
}

// The slot of a send to the front, as mote_osi_queue_slot gives a send's:
// masked, or -1 unmasked; mote_osi_queue_front_done counts it in. (A
// callback of its own, which only the Wi-Fi table calls: the BLE
// controller's images do not carry it.)
#[c_callback]
fn mote_osi_queue_front(id: u32, ms: u32) -> i32 {
    let until = deadline(ms)
    loop {
        mote_osi_mask()
        if let Some(off) = o.queue_front_slot(&QUEUES, id) {
            return off as i32
        }
        if !block(o.W_SEND, id, ms, until) {
            return -1
        }
    }
}

#[c_callback]
fn mote_osi_queue_front_done(id: u32) {
    o.queue_front_done(&mut QUEUES, id)
    let bits = o.waiters(&mut THREADS, o.W_RECV, id)
    mote_osi_unmask()
    wake(bits)
}

#[c_callback]
fn mote_osi_queue_waiting(id: u32) -> u32 { o.queue_count(&QUEUES, id) }

#[c_callback]
fn mote_osi_group_new() -> u32 {
    mote_osi_mask()
    let id = o.group_new(&mut GROUPS)
    mote_osi_unmask()
    id
}

#[c_callback]
fn mote_osi_group_free(id: u32) {
    mote_osi_mask()
    o.group_free(&mut GROUPS, id)
    mote_osi_unmask()
}

// The bits after setting: every thread waiting on the group tests its
// wait again. In an ISR too.
#[c_callback]
fn mote_osi_group_set(id: u32, bits: u32) -> u32 {
    mote_osi_mask()
    let v = o.group_change(&mut GROUPS, id, bits, 0)
    let w = o.waiters(&mut THREADS, o.W_GROUP, id)
    mote_osi_unmask()
    wake(w)
    v
}

// The bits before clearing (xEventGroupClearBits's answer).
#[c_callback]
fn mote_osi_group_clear(id: u32, bits: u32) -> u32 {
    mote_osi_mask()
    let v = o.group_change(&mut GROUPS, id, 0, 0)
    let _ = o.group_change(&mut GROUPS, id, 0, bits)
    mote_osi_unmask()
    v
}

// Waits up to ms for the bits (all, or any): the bits seen when the wait
// was met (cleared when `clear`), or those there are when it timed out.
#[c_callback]
fn mote_osi_group_wait(id: u32, bits: u32, clear: u32, all: u32, ms: u32) -> u32 {
    let until = deadline(ms)
    loop {
        mote_osi_mask()
        if let Some(v) = o.group_take(&mut GROUPS, id, bits, all != 0, clear != 0) {
            mote_osi_unmask()
            return v
        }
        if !block(o.W_GROUP, id, ms, until) {
            mote_osi_mask()
            let v = o.group_change(&mut GROUPS, id, 0, 0)
            mote_osi_unmask()
            return v
        }
    }
}

// Each thread's own semaphore (max 1, empty at first), made when it first
// asks; index 0 is the one outside every thread.
static var THREAD_SEM: [u32; o.THREADS + 1] = [0; o.THREADS + 1]

#[c_callback]
fn mote_osi_thread_sem() -> u32 {
    let me = esp_osi_thread() as usize
    if me > o.THREADS {
        return 0
    }
    if THREAD_SEM[me] == 0 {
        THREAD_SEM[me] = mote_osi_sem_new(1, 0)
    }
    THREAD_SEM[me]
}

// The calling thread sleeps ms milliseconds (a tick is one); outside a
// thread nothing can sleep, and it returns at once.
#[c_callback]
fn mote_osi_delay(ms: u32) {
    let until = deadline(ms)
    loop {
        mote_osi_mask()
        if !block(o.W_DELAY, 0, if ms == 0 { 1 } else { ms }, until) {
            return
        }
    }
}

#[c_callback]
fn mote_osi_block_size(off: u32) -> u32 {
    mote_osi_mask()
    let n = o.block_size(&HEAP, off)
    mote_osi_unmask()
    n
}

#[c_callback]
fn mote_osi_heap_free() -> u32 {
    mote_osi_mask()
    if HEAP.n == 0 {
        o.heap_init(&mut HEAP, esp_osi_heap_size())
    }
    let n = HEAP.size - HEAP.used
    mote_osi_unmask()
    n
}

// The executor's microseconds, which wrap every 71 minutes, as 64 bits
// (esp_timer_get_time): the driver asks often enough to see each wrap.
static var TIME_HI: u32 = 0
static var TIME_LAST: u32 = 0

#[c_callback]
fn mote_osi_time_us() -> u64 {
    mote_osi_mask()
    let now = event.now()
    if now < TIME_LAST {
        TIME_HI +%= 1
    }
    TIME_LAST = now
    let t = ((TIME_HI as u64) << 32) | now as u64
    mote_osi_unmask()
    t
}
