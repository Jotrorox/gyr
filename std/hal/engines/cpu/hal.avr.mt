// The cpu engine's handle at run time on AVR (docs/program.md §17.4).
// Every function is an instance for the program's place (assign.mt): M is
// its state slot, B and O are 0; img is its Image, the flash constant.
// The routine (the Image's code) runs through run_code with the slot's
// State: from load (its start: the pins driven low, then it stops before
// the body), and from start, push, pop and irq, each of which runs it
// while it can go on (kick): a burst with interrupts masked until a FIFO
// stalls it, the CPU free in between.

use exec.event
use hal.cpu
use hal.engines.cpu.tick0
use hal.engines.cpu.tick1

// What the routine reads and writes at the offsets of isa.avr.mt (S_*):
// the words first, so that nothing is padded.
pub struct State {
    pub ring: [u32; 4],   // the in FIFO: written at head by push, read at tail
    pub oring: [u32; 4],  // the out FIFO: written at ohead by the body
    pub res: u16,         // where it resumes: a word offset into its code
    pub status: u8,       // why it last returned (ST_*)
    pub run: u8,          // started
    pub flags: u8,        // irq flags: raised by the body, cleared by irq(n)
    pub sreg: u8,         // SREG at the routine's entry
    pub head: u8,
    pub tail: u8,
    pub ohead: u8,
    pub otail: u8,
    pub ptr: [u8; 8],     // each group's PINx (data address)
    pub mask: [u8; 8],    // each group's pins in its port
    pub seen: u8,         // flags when it last stalled at irq wait
    pub regs: [u8; 24],   // the registers it keeps between calls
}

static var STATE: [State; 2] = [State {
    ring: [0; 4], oring: [0; 4], res: 0, status: 0, run: 0, flags: 0, sreg: 0, head: 0, tail: 0,
    ohead: 0, otail: 0, ptr: [0; 8], mask: [0; 8], seen: 0, regs: [0; 24],
}; 2]

// Calls the routine at code with the state: its status.
#[intrinsic] #[isr_safe] fn run_code(st: &mut State, code: &Image) -> u8

// P.load(GROUP = pin, ...): the state set up (group g's byte of pins and
// more: its port's PINx I/O address << 3 | its first bit), then the routine's start:
// each driven group's pins outputs, low; it stops before the body.
pub fn load<B: u32, M: u32, O: u32>(img: &flash Image, pins: u32, more: u32) {
    if B != 0 {
        isr_load<M>(img, pins, more)
        return
    }
    let st = &mut STATE[M]
    st.run = 0
    st.flags = 0
    st.head = 0
    st.tail = 0
    st.ohead = 0
    st.otail = 0
    var w = pins
    var g: u8 = 0
    while g < 8 {
        let n = img.counts[g]
        let p = w as u8
        w = if g == 3 { more } else { w >> 8 }
        if n != 0 {
            st.ptr[g] = (p >> 3) + 0x20
            var m: u8 = 0
            var k: u8 = 0
            while k < n {
                m = m << 1 | 1
                k += 1
            }
            st.mask[g] = m << (p & 7)
        }
        g += 1
    }
    st.res = img.start
    st.status = ST_FRESH
    let _ = run_code(st, img)
}

// Can the routine go on: it is running, and what stalled it has changed.
fn ready<M: u32>() -> bool {
    let st = &STATE[M]
    if st.run == 0 {
        return false
    }
    if st.status == ST_FRESH {
        return true
    }
    if st.status == ST_IN {
        return st.head != st.tail
    }
    if st.status == ST_OUT {
        return (st.ohead + 1) & (DEPTH - 1) != st.otail
    }
    if st.status == ST_IRQ {
        return st.flags != st.seen
    }
    if st.status == ST_PIN {
        return true
    }
    false
}

// Runs the routine for as long as it can go on.
fn kick<M: u32>(img: &Image) {
    while ready<M>() {
        let st = &mut STATE[M]
        let s = run_code(st, img)
        if s == ST_IRQ {
            st.seen = st.flags
        }
        if s == ST_PIN {
            return     // one look at the pin a call: the caller polls
        }
    }
}

pub fn start<B: u32, M: u32, O: u32>(img: &Image) {
    if B != 0 {
        // resume<M>'s body, so that soon is called twice and stays a
        // function (docs/passes.md §9)
        let s = cpu.mask()
        ISR.st[M].run = 1
        if can_go(M) {
            on<M>()
            while soon(M) && set_compare<M>(ISR.clk[M].hw) {}
        }
        cpu.unmask(s)
        return
    }
    STATE[M].run = 1
    kick<M>(img)
}

// stop(): the routine is not run again until start; a burst in progress
// has already ended (it runs with interrupts masked). In isr mode: no
// step after the one that runs, if any.
pub fn stop<B: u32, M: u32, O: u32>(img: &Image) {
    if B != 0 {
        let s = cpu.mask()
        ISR.st[M].run = 0
        off<M>()
        cpu.unmask(s)
        return
    }
    STATE[M].run = 0
}

// restart(): the body from the top: the start again (the driven pins low,
// the counters reset; the FIFOs kept), then on when running.
pub fn restart<B: u32, M: u32, O: u32>(img: &Image) {
    if B != 0 {
        let s = cpu.mask()
        off<M>()
        let st = &mut ISR.st[M]
        st.res = img.start
        st.status = ST_FRESH
        let _ = run_code(st, img)
        cpu.unmask(s)
        resume<M>()
        return
    }
    let st = &mut STATE[M]
    st.res = img.start
    st.status = ST_FRESH
    let _ = run_code(st, img)
    kick<M>(img)
}

// set_clock(f) (docs/program.md §17.11.7): in isr mode the step table in
// RAM rescaled for a program clock of f, clamped to the range the Image
// gives (every entry within the timer's count, every gap at least the isr
// minimum): each entry's program cycles at f's ticks, the core cycles of
// the engine's own code as they were. A burst's timing is cycle-counted
// code, which nothing rescales: set_clock on one is refused where it is
// called (cpu.mt's check_call), as on an Image without set_clock's table.
pub fn set_clock<B: u32, M: u32, O: u32>(img: &Image, f: Frequency) {
    if B == 0 {
        return
    }
    let mark = img.code[MAX_CODE - 1] as usize
    let n = mark & 0xFF
    if mark & 0x4000 == 0 {
        return
    }
    let base = MAX_CODE - 1 - 4 * n
    let lo = img.code[base - 2] as u64 | (img.code[base - 1] as u64) << 16
    let hi = img.code[base - 4] as u64 | (img.code[base - 3] as u64) << 16
    var hz = (f / 1.hz()) as u64
    if hz < lo {
        hz = lo
    }
    if hz > hi {
        hz = hi
    }
    let orig = (if img.clock == 0 { img.hz } else { img.clock }) as u64
    let per = ((CPU_TIMER_HZ as u64) << 24) / hz
    let per0 = ((CPU_TIMER_HZ as u64) << 24) / orig
    let s = cpu.mask()
    var k: usize = 1
    while k <= n {
        let raw = (img.code[MAX_CODE - 1 - 2 * k] as u32 | (img.code[MAX_CODE - 2 * k] as u32) << 16) as i32 as i64
        let te = (img.code[MAX_CODE - 1 - 2 * n - 2 * k] as u32 | (img.code[MAX_CODE - 2 * n - 2 * k] as u32) << 16) as i32 as i64
        let v = raw + te * per as i64 / 65536 - te * per0 as i64 / 65536
        ISR.dt[M][k] = v as u32
        k += 1
    }
    cpu.unmask(s)
}

fn full<M: u32>() -> bool {
    let st = &STATE[M]
    (st.head + 1) & (DEPTH - 1) == st.tail
}

fn put_word<M: u32>(img: &Image, k: u32, v: u32) {
    let st = &mut STATE[M]
    st.ring[st.head] = v << img.adj[k]
    st.head = (st.head + 1) & (DEPTH - 1)
}

pub fn try_push<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) -> bool {
    if B != 0 {
        if ifull<M>() {
            return false
        }
        iput<M>(img, k, v)
        return true
    }
    kick<M>(img)
    if full<M>() {
        return false
    }
    put_word<M>(img, k, v)
    kick<M>(img)
    true
}

pub async fn push<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) {
    if B != 0 {
        loop {
            event.register(&ISR.pushw[M])
            if !ifull<M>() {
                break
            }
            await event.pending()
        }
        iput<M>(img, k, v)
        return
    }
    kick<M>(img)
    while full<M>() {
        await event.pending()
        kick<M>(img)
    }
    put_word<M>(img, k, v)
    kick<M>(img)
}

pub fn push_block<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) {
    if B != 0 {
        while ifull<M>() {}
        iput<M>(img, k, v)
        return
    }
    kick<M>(img)
    while full<M>() {
        kick<M>(img)
    }
    put_word<M>(img, k, v)
    kick<M>(img)
}

fn empty<M: u32>() -> bool {
    let st = &STATE[M]
    st.ohead == st.otail
}

fn take<M: u32>(img: &Image, k: u32) -> u32 {
    let st = &mut STATE[M]
    let w = st.oring[st.otail] >> img.adj[k]
    st.otail = (st.otail + 1) & (DEPTH - 1)
    w
}

async fn pop_wait<M: u32>(img: &Image) {
    kick<M>(img)
    while empty<M>() {
        await event.pending()
        kick<M>(img)
    }
}

pub async fn pop_u8<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u8 {
    if B != 0 {
        await ipop_wait<M>()
        let w = itake<M>(img, k)
        return w as u8
    }
    await pop_wait<M>(img)
    let w = take<M>(img, k)
    w as u8
}

pub async fn pop_u16<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u16 {
    if B != 0 {
        await ipop_wait<M>()
        let w = itake<M>(img, k)
        return w as u16
    }
    await pop_wait<M>(img)
    let w = take<M>(img, k)
    w as u16
}

pub async fn pop_u32<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u32 {
    if B != 0 {
        await ipop_wait<M>()
        let w = itake<M>(img, k)
        return w
    }
    await pop_wait<M>(img)
    let w = take<M>(img, k)
    w
}

fn pop_spin<M: u32>(img: &Image, k: u32) -> u32 {
    kick<M>(img)
    while empty<M>() {
        kick<M>(img)
    }
    let w = take<M>(img, k)
    w
}

pub fn pop_u8_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u8 { pop_any<B, M>(img, k) as u8 }
pub fn pop_u16_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u16 { pop_any<B, M>(img, k) as u16 }
pub fn pop_u32_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u32 { pop_any<B, M>(img, k) }

fn pop_any<B: u32, M: u32>(img: &Image, k: u32) -> u32 {
    if B != 0 {
        while iempty<M>() {}
        let w = itake<M>(img, k)
        return w
    }
    pop_spin<M>(img, k)
}

fn try_pop<M: u32>(img: &Image, k: u32) -> Option<u32> {
    kick<M>(img)
    if empty<M>() {
        return None
    }
    let w = take<M>(img, k)
    Some(w)
}

pub fn try_pop_u8<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u8> {
    if let Some(w) = try_pop_any<B, M>(img, k) { Some(w as u8) } else { None }
}

pub fn try_pop_u16<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u16> {
    if let Some(w) = try_pop_any<B, M>(img, k) { Some(w as u16) } else { None }
}

pub fn try_pop_u32<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u32> {
    try_pop_any<B, M>(img, k)
}

fn try_pop_any<B: u32, M: u32>(img: &Image, k: u32) -> Option<u32> {
    if B != 0 {
        if iempty<M>() {
            return None
        }
        let w = itake<M>(img, k)
        return Some(w)
    }
    try_pop<M>(img, k)
}

// irq(n): until the body raises flag n, which is then cleared (a body at
// `irq wait n` goes on).
fn flag<M: u32>(img: &Image, n: u8) -> bool {
    kick<M>(img)
    let st = &mut STATE[M]
    if (st.flags >> n) & 1 == 0 {
        return false
    }
    st.flags = st.flags & ~((1 as u8) << n)
    kick<M>(img)
    true
}

pub async fn irq<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B != 0 {
        loop {
            event.register(&ISR.irqw[M])
            if iflag<M>(n) {
                return
            }
            await event.pending()
        }
    }
    while !flag<M>(img, n) {
        await event.pending()
    }
}

pub fn irq_block<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B != 0 {
        while !iflag<M>(n) {}
        return
    }
    while !flag<M>(img, n) {}
}

// h.irq_set(n) and h.irq_clear(n) (docs/program.md §4): flag n raised or
// cleared from the CPU, as a PIO block's IRQ_FORCE and IRQ write it. A body
// at `wait irq n` goes on when it is raised (and clears it), one at `irq
// wait n` when it is cleared. A burst's flags are its own; in isr mode the
// programs share one byte, as a PIO block's machines share its flags.
pub fn irq_set<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B != 0 {
        let s = cpu.mask()
        ISR.flags = ISR.flags | (1 as u8) << n
        ISR.st[M].flags = ISR.flags
        cpu.unmask(s)
        resume<M>()
        return
    }
    STATE[M].flags = STATE[M].flags | (1 as u8) << n
    kick<M>(img)
}

pub fn irq_clear<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B != 0 {
        let s = cpu.mask()
        ISR.flags = ISR.flags & ~((1 as u8) << n)
        ISR.st[M].flags = ISR.flags
        cpu.unmask(s)
        resume<M>()
        return
    }
    STATE[M].flags = STATE[M].flags & ~((1 as u8) << n)
    kick<M>(img)
}

// ---- isr mode (docs/program.md §17.11) -------------------------------------------

// A program's clock in isr mode: times in 1/256 ticks of the timer (Timer1's
// ticks are core cycles), modulo 2^32: the compare its step ran at (when)
// and its region's anchor; the tick (modulo 2^24) of the compare armed for
// it (at), and whether that is a chunk on the way to when (more).
pub struct Clock {
    pub when: u32,
    pub anchor: u32,
    pub at: u32,
    pub more: bool,
    pub on: bool,     // a compare is armed for it
    pub hw: u32,      // the counter's value of a step that starts soon
    pub poll: bool,   // the step armed is a poll's
    pub lead: bool,   // or a region's first
    pub p0: u32,      // the least lateness of a step: its interrupt's latency
}

// The programs in isr mode, shared with the timer's interrupt: a sync
// struct (docs/exec.md §14.7), whose fields only this module writes; the
// tasks mask interrupts around what they change. st is each program's
// routine state (State, as for a burst), img its Image, dt its step table
// (isr.mt) in RAM, pushw, popw and irqw the full executor's waker slots of
// its waits.
#[sync]
pub struct Shared {
    st: [State; 2],
    img: [Option<&flash Image>; 2],
    dt: [[u32; 17]; 2],
    clk: [Clock; 2],
    flags: u8,                // the flags the programs in isr mode share
    pushw: [Atomic<u8>; 2],
    popw: [Atomic<u8>; 2],
    irqw: [Atomic<u8>; 2],
}

static ISR: Shared = Shared.new()

// A compare 50 µs ahead, for a step that starts now (longer than the
// runtime takes to set it).
const SOON: u32 = CPU_TIMER_HZ / 20_000 + 8

// The longest wait one compare covers: less than half the counter (the
// ATtiny85's Timer1 has 8 bits).
const SPAN: u32 = if CPU_TIMER_BITS == 8 { 0x7F } else if CPU_TIMER_BITS == 16 { 0x7FFF } else { 0x3F_FFFF }

// The compiler calls loadedN() where a program placed on block N is
// loaded (docs/program.md §10.1): block 1 + M is isr mode on slot M, and
// the call makes the program use the slot's handler module.
pub fn loaded1() { tick0.wanted() }
pub fn loaded2() { tick1.wanted() }

fn isr_load<M: u32>(img: &flash Image, pins: u32, more: u32) {
    let s = cpu.mask()
    off<M>()
    ISR.clk[M].p0 = 0xFF_FFFF
    ISR.img[M] = Some(img)
    var k: usize = 1
    while k <= (img.code[MAX_CODE - 1] & 0xFF) as usize {
        ISR.dt[M][k] = img.code[MAX_CODE - 1 - 2 * k] as u32 | (img.code[MAX_CODE - 2 * k] as u32) << 16
        k += 1
    }
    let st = &mut ISR.st[M]
    st.run = 0
    st.head = 0
    st.tail = 0
    st.ohead = 0
    st.otail = 0
    var w = pins
    var g: u8 = 0
    while g < 8 {
        let n = img.counts[g]
        let p = w as u8
        w = if g == 3 { more } else { w >> 8 }
        if n != 0 {
            st.ptr[g] = (p >> 3) + 0x20
            var m: u8 = 0
            var j: u8 = 0
            while j < n {
                m = m << 1 | 1
                j += 1
            }
            st.mask[g] = m << (p & 7)
        }
        g += 1
    }
    st.res = img.start
    st.status = ST_FRESH
    let _ = run_code(st, img)
    cpu.unmask(s)
}

// The timer's tick modulo 2^24 when its counter reads hw, from a tick r
// less than a wrap of the counter before.
#[isr_safe]
fn now24(r: u32, hw: u32) -> u32 {
    if CPU_TIMER_BITS == 8 {
        (r +% ((hw -% r) & 0xFF)) & 0xFF_FFFF
    } else if CPU_TIMER_BITS == 16 {
        (r +% ((hw -% r) & 0xFFFF)) & 0xFF_FFFF
    } else {
        hw & 0xFF_FFFF
    }
}

#[isr_safe]
fn set_compare<M: u32>(at: u32) -> bool {
    if M == 0 { cpu_timer_set0(at) } else { cpu_timer_set1(at) }
}

// Plans slot m's compare for its clock's when (now the tick, hw the
// counter's reading), through a chunk of SPAN / 2 when it is further than
// SPAN: the counter's value for it into hw, true; false when when is due
// already. (Called from soon and waits, so that it stays one function.)
#[isr_safe]
fn plan(m: u32, now: u32, hw: u32) -> bool {
    let c = &mut ISR.clk[m]
    var d = ((c.when >> 8) -% now) & 0xFF_FFFF
    if d >= 0x80_0000 || d < 2 {
        return false
    }
    c.more = d > SPAN
    if c.more {
        d = SPAN / 2
    }
    c.at = (now +% d) & 0xFF_FFFF
    c.hw = hw +% d
    c.on = true
    true
}

// The step that starts: how late it is against its compare, less the
// least lateness seen (the interrupt's own latency); a region's first
// step (its lead) that comes later than that, held up by another
// interrupt, moves the region's timeline on with it, so that its events
// keep their gaps (a region's time is free, docs/program.md §17.11).
#[isr_safe]
fn slide(m: u32) {
    let c = &mut ISR.clk[m]
    let late = (now24(c.at, cpu_timer_now()) -% (c.when >> 8)) & 0xFF_FFFF
    if late >= 0x80_0000 {
        return
    }
    if late < c.p0 {
        c.p0 = late
    }
    if c.lead {
        let s = (late - c.p0) << 8
        c.anchor = c.anchor +% s
        c.when = c.when +% s
    }
}

// Plans slot m's next compare from the counter now: true when the step is
// due at once instead. A poll that comes late looks again SOON from now,
// not at once (a pin's poll has its tolerance anyway).
#[isr_safe]
fn due(m: u32) -> bool {
    let c = &mut ISR.clk[m]
    let hw = cpu_timer_now()
    let now = now24(c.at, hw)
    if plan(m, now, hw) {
        return false
    }
    if !c.poll {
        return true
    }
    c.when = (now +% SOON) << 8
    !plan(m, now, hw)
}

// Arms compare M for the next step (or a chunk on the way to it): true
// when it is armed in time, false when the step is due, to run at once.
#[isr_safe]
fn waits<M: u32>() -> bool {
    loop {
        if due(M) {
            return false
        }
        if !set_compare<M>(ISR.clk[M].hw) {
            return true
        }
        // the count passed the compare while it was set: plan again
    }
}

fn off<M: u32>() {
    ISR.clk[M].on = false
    if M == 0 { cpu_timer_off0() } else { cpu_timer_off1() }
}

// Whether slot m's routine can go on (its FIFO has a word, room, its
// flag) and has no step armed.
fn can_go(m: u32) -> bool {
    let st = &ISR.st[m]
    if st.run == 0 || ISR.clk[m].on {
        return false
    }
    if st.status == ST_IN {
        return st.head != st.tail
    }
    if st.status == ST_OUT {
        return (st.ohead + 1) & (DEPTH - 1) != st.otail
    }
    if st.status == ST_IRQ {
        return st.flags != st.seen
    }
    st.status == ST_FRESH
}

// A step soon, when the routine can go on.
fn resume<M: u32>() {
    let s = cpu.mask()
    if can_go(M) {
        on<M>()
        while soon(M) && set_compare<M>(ISR.clk[M].hw) {}
    }
    cpu.unmask(s)
}

fn on<M: u32>() {
    if M == 0 { cpu_timer_on0() } else { cpu_timer_on1() }
}

// When slot m's routine can go on: its clock set for a step SOON ticks
// from now (hw the counter's value then), true.
fn soon(m: u32) -> bool {
    if !can_go(m) {
        return false
    }
    let c = &mut ISR.clk[m]
    let hw = cpu_timer_now()
    let now = hw & 0xFF_FFFF
    c.at = now
    c.when = (now +% SOON) << 8
    c.anchor = c.when
    c.poll = false
    c.lead = false
    plan(m, now, hw)
}

// The timer's interrupt for slot M (tick0, tick1): the step that is due,
// the next compare (from the anchor or the step's own, plus the entry the
// routine names), and the tasks' wakes.
#[isr_safe]
pub fn isr_step<M: u32>() {
    let c = &mut ISR.clk[M]
    if !c.on {
        return
    }
    // a chunk of a long wait: the next chunk, or the step (due() also
    // called here, so that it stays one function, docs/passes.md §9)
    if c.more && !due(M) && !set_compare<M>(c.hw) {
        return
    }
    let img = if let Some(i) = ISR.img[M] { i } else { return }
    loop {
        slide(M)
        let st = &mut ISR.st[M]
        let tail = st.tail
        let ohead = st.ohead
        st.flags = ISR.flags
        let s = run_code(st, img)
        let raised = st.flags != ISR.flags
        ISR.flags = st.flags
        if st.tail != tail || st.ohead != ohead || raised {
            event.fire(&ISR.pushw[M])
            event.fire(&ISR.popw[M])
            event.fire(&ISR.irqw[M])
            event.wake()
        }
        if s != ST_TIME {
            // a stall or the end: no step until a task lets it go on
            c.on = false
            if M == 0 { cpu_timer_off0() } else { cpu_timer_off1() }
            if s == ST_IRQ {
                st.seen = st.flags
            }
            return
        }
        let a = st.regs[1]
        if a != 0 {
            c.anchor = c.anchor +% ISR.dt[M][a]
            st.regs[1] = 0
        }
        let r = st.regs[2]
        if r != 0 {
            let raw = st.regs[3] as u32 | (st.regs[4] as u32) << 8
            let base = if r >= 0x80 { c.when } else { now24(c.at, raw) << 8 }
            c.anchor = base +% ISR.dt[M][r & 0x3F]
            st.regs[2] = 0
        }
        let k = st.regs[0]
        c.poll = k >= 0x80
        c.lead = (k & 0x40) != 0
        c.when = (if k >= 0x80 { c.when } else { c.anchor }) +% ISR.dt[M][k & 0x3F]
        if waits<M>() {
            return
        }
        // late: the step now, the timeline kept
    }
}

fn ifull<M: u32>() -> bool {
    let st = &ISR.st[M]
    (st.head + 1) & (DEPTH - 1) == st.tail
}

fn iput<M: u32>(img: &Image, k: u32, v: u32) {
    let s = cpu.mask()
    let st = &mut ISR.st[M]
    st.ring[st.head] = v << img.adj[k]
    st.head = (st.head + 1) & (DEPTH - 1)
    cpu.unmask(s)
    resume<M>()
}

fn iempty<M: u32>() -> bool {
    let st = &ISR.st[M]
    st.ohead == st.otail
}

fn itake<M: u32>(img: &Image, k: u32) -> u32 {
    let s = cpu.mask()
    let st = &mut ISR.st[M]
    let w = st.oring[st.otail] >> img.adj[k]
    st.otail = (st.otail + 1) & (DEPTH - 1)
    cpu.unmask(s)
    resume<M>()
    w
}

async fn ipop_wait<M: u32>() {
    loop {
        event.register(&ISR.popw[M])
        if !iempty<M>() {
            return
        }
        await event.pending()
    }
}

// Flag n, raised by a program in isr mode: cleared, true.
fn iflag<M: u32>(n: u8) -> bool {
    let s = cpu.mask()
    let up = (ISR.flags >> n) & 1 != 0
    if up {
        ISR.flags = ISR.flags & ~((1 as u8) << n)
        ISR.st[M].flags = ISR.flags
    }
    cpu.unmask(s)
    if up {
        resume<M>()
    }
    up
}
