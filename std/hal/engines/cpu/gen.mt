// The body to a routine (docs/program.md §17.3): one walk over the
// sequence AST in order, emitting the instruction set's code (isa.avr.mt,
// isa.arm.mt) and keeping two clocks along the path being emitted: c, the
// core cycles since the region began, and te, the body's cycles since
// then. A region begins where the routine resumes (its start, after a
// stall), after a word is taken from or given to a FIFO and after a wait
// on a pin: what lies before is outside the count, as a stalled stream is
// on PIO. In a region every constraint point — a pin write or read, an
// if's test, a loop's head, a join — sits at its cycle: want(te) = round(te
// × hz / clock), plus the region's lag, which the first constraint point
// fixes; code that reaches a later one too late is the error "too slow",
// at the wait before it, naming the cycles it has and the cycles it needs.

use std.program.{Header, Body, Block, S, E, Un, Bin, Place, IrqOp, Dir, Shift, Span, Msg, msg, put, put_num, put_name, fail}

pub const NOLAB: u16 = 0xFFFF
pub const MAX_LABS: usize = 128
pub const MAX_FIX: usize = 160
pub const MAX_EV: usize = 48

// Pin group state (Gen.pk): what the walker knows a driven group holds.
pub const PK_K: u8 = 0       // the constant pv
pub const PK_V: u8 = 1       // the 1-bit value pvl (a 1-pin group)
pub const PK_D: u8 = 2       // what its register cur holds
pub const PK_U: u8 = 3       // unknown

// A value the walker holds (Val.kind).
pub const VK_NONE: u8 = 0
pub const VK_REG: u8 = 1     // n bytes (AVR) or one register (Thumb) from reg, zero-extended
pub const VK_BITS: u8 = 2    // n bits of in stream s at offset off of its shift register
pub const VK_CONST: u8 = 3   // c

pub struct Val {
    pub kind: u8,
    pub reg: u8,
    pub n: u8,
    pub s: u8,
    pub off: u8,
    pub c: u32,
}

#[comptime]
pub fn vnone() -> Val { Val { kind: VK_NONE, reg: 0, n: 0, s: 0, off: 0, c: 0 } }

#[comptime]
pub fn vconst(c: u32) -> Val { Val { kind: VK_CONST, reg: 0, n: 0, s: 0, off: 0, c: c } }

#[comptime]
pub fn vreg(r: u8, n: u8) -> Val { Val { kind: VK_REG, reg: r, n: n, s: 0, off: 0, c: 0 } }

#[comptime]
pub fn vbits(s: u8, off: u8, n: u8) -> Val { Val { kind: VK_BITS, reg: 0, n: n, s: s, off: off, c: 0 } }

// A branch or an immediate to resolve when the labels are placed.
pub struct Fix {
    pub at: u16,     // the halfword
    pub lab: u16,
    pub kind: u8,    // the instruction set's kinds
}

// One pin event of the contract (docs/program.md §17.3): the halfword of
// its instruction, the region's first halfword, the core cycles from
// there it should take (want + lag) and the statement.
pub struct Ev {
    pub at: u16,
    pub rfrom: u16,
    pub cycles: u32,
    pub te: u32,
    pub sp: Span,
    pub read: bool,
    pub kind: u8,            // EV_WRITE, EV_READ, EV_PASS
    pub want: u32,           // core cycles from the anchor along path
    pub path: [u16; ..32],   // the halfword ranges run from the anchor: start, end pairs
    pub taken: bool,         // the path's last instruction is a branch taken (a pass's jump back)
}

pub const EV_WRITE: u8 = 0
pub const EV_READ: u8 = 1
pub const EV_PASS: u8 = 2

// A stream as the routine keeps it.
pub struct Strm {
    pub reg: u8,       // its shift register: nb bytes / one register
    pub nb: u8,
    pub count: u8,     // bits of each word
    pub left: bool,
    pub used: u8,      // bits taken (given) of the current word, statically; count: none left
    pub rel: u8,       // bits taken since the register was last shifted
    pub cnt: u8,       // a word loop's pass counter register, NONE
}

pub struct Gen {
    pub img: Image,
    pub fix: [Fix; ..MAX_FIX],
    pub labs: [u16; ..MAX_LABS],
    pub ev: [Ev; ..MAX_EV],
    // timing
    pub hz: u64,
    pub clk: u64,
    pub c: u32,
    pub te: u32,
    pub lag: i32,
    pub lag_set: bool,
    pub lag_te: u32,        // the te whose want() the lag was measured against (0: a floor)
    pub cte: i64,           // the program cycles c holds in its pads (isr mode's set_clock, isr.mt)
    pub rfrom: u16,         // the region's first halfword
    pub last: Span,        // the last wait (or statement), for too-slow messages
    pub last_wait: u32,
    pub prev: Span,        // the constraint point before
    pub prev_te: u32,
    pub prev_set: bool,
    pub prev_what: [u8; ..32],
    // pins
    pub pk: [u8; 8],
    pub pv: [u32; 8],
    pub pvl: [Val; 8],
    pub cur: [u8; 8],      // a group's cur register, NONE
    pub mask: [u8; 8],     // a group's mask register
    pub rd: [u8; 8],       // a group of several pins: the register its read gives (AVR), NONE
    // streams, variables
    pub st: [Strm; 4],
    pub vars: [Val; 8],
    pub vdepth: [u8; 8],
    pub depth: u8,
    // registers
    pub used: u32,         // registers ever allocated (bit r)
    pub persist: [u8; ..32],
    pub free_hi: [u8; ..16],
    pub free_lo: [u8; ..16],
    // out-of-line code to emit at the end: pulls and pushes
    pub tails: [Tail; ..8],
    pub start: u16,
    // the instruction set's
    pub labx: [u16; 4],     // exit, start code, -, the body
    pub vbits: [u8; 8],     // a variable's bits
    pub togs: [u32; ..8],   // toggle constants: group << 16 | value
    pub togr: [u8; ..8],    // their registers
    pub room: [u8; 4],      // an out stream's room for this pass (0: none)
    pub inits: [u16; ..16], // registers set at the start: register | value << 8
    pub nevt: u32,          // events so far
    pub exr: u8,            // Thumb: an expression's register, NONE
    pub probe: bool,        // walking a loop's pass only to find its first event
    pub pf_set: bool,       // that event: found, its earliest cycle, its te, its region
    pub pf_c: u32,
    pub pf_te: u32,
    pub pf_from: u16,
    pub vpath: [u16; ..32], // the code run since the anchor (region start, loop head or exit)
    pub vc: u32,            // c at the anchor
    pub vte: u32,           // te at the anchor
    // isr mode (isr.mt)
    pub isr: bool,
    pub ymin: u32,          // a pad of this many cycles or more is a yield
    pub dts: [Dt; ..MAX_DT],
    pub ny: u32,            // yields on the path walked: the fewest of an if's two ways
    pub nyx: u32,           // the most
    pub floor: i32,         // the region's lag is at least this (a wait on a pin's region)
    pub floor_set: bool,
    pub deciding: bool,     // walking a statement to see whether a yield goes before it
    pub sel: Sel,
    pub lead_due: bool,     // a region began: its lead before its first constrained statement
    pub lead_slide: bool,
    // the selection's scan (isr.mt)
    pub scan: bool,
    pub gmin: u32,          // the shortest gap between two pin events, in program cycles
    pub gmin_sp: Span,
    pub pmin: u32,          // the shortest time from a wait on a pin to the event after it
    pub pmin_sp: Span,
    pub ev_set: bool,       // the last pin event: its te and region
    pub ev_te: u32,
    pub ev_from: u16,
    pub pinreg: bool,       // the region began at a wait on a pin
    pub fmark: bool,        // a loop's pass looks for its first pin event
    pub fev: u32,
    pub fev_sp: Span,
}

// A word loop's pull or push, emitted after the body: its label, the label
// to come back to, the stream and the pass counter's reload.
pub struct Tail {
    pub lab: u16,
    pub back: u16,
    pub s: u8,
    pub passes: u8,
    pub out: bool,
    pub c: u32,      // the walk's cycle where the pass counter sends it out (isr mode: its stall's anchor)
    pub cte: i64,    // the program cycles c holds (isr.mt)
}

// ---- labels and code ---------------------------------------------------------

#[comptime]
pub fn label(g: &mut Gen, h: &Header) -> u16 {
    if g.labs.len() == MAX_LABS {
        fail(h.sp, &engine_msg(h, "'s body needs more than 128 labels on the cpu engine"))
    }
    g.labs.push(NOLAB)
    (g.labs.len() - 1) as u16
}

#[comptime]
pub fn place(g: &mut Gen, lab: u16) {
    g.labs[lab as usize] = g.img.len
}

#[comptime]
pub fn emit(g: &mut Gen, h: &Header, w: u16, cycles: u32) {
    if g.scan {
        // the selection's walk counts cycles only (a burst may not fit
        // where isr mode does)
        g.img.len += 1
        g.c += cycles
        return
    }
    if g.img.len as usize == MAX_CODE {
        var m = engine_msg(h, " lowers to more than ")
        put_num(&mut m, (MAX_CODE * 2) as u64)
        put(&mut m, " bytes of code on the cpu engine, the most an Image holds (MAX_CODE)")
        fail(h.sp, &m)
    }
    g.img.code[g.img.len as usize] = w
    let n = g.vpath.len()
    if n >= 2 && g.vpath[n - 1] == g.img.len {
        g.vpath[n - 1] += 1
    } else if n < 30 {
        g.vpath.push(g.img.len)
        g.vpath.push(g.img.len + 1)
    }
    g.img.len += 1
    g.c += cycles
}

#[comptime]
pub fn fixup(g: &mut Gen, h: &Header, lab: u16, kind: u8) {
    if g.fix.len() == MAX_FIX {
        fail(h.sp, &engine_msg(h, "'s body needs more than 160 jumps on the cpu engine"))
    }
    g.fix.push(Fix { at: g.img.len, lab: lab, kind: kind })
}

// ---- time --------------------------------------------------------------------

// The core cycles of te body cycles, rounded.
#[comptime]
pub fn want(g: &Gen, te: u32) -> u32 {
    ((te as u64 * g.hz * 2 + g.clk) / (2 * g.clk)) as u32
}

// A new region: what came before is outside the count. In isr mode the
// region's anchor is read from the timer here, and its first step is a
// lead later (isr.mt).
#[comptime]
pub fn region(g: &mut Gen, h: &Header) {
    region_lead(g, h, true)
}

// slide: in isr mode, a late lead moves the region's timeline on (after a
// word or a flag: the region's time is free); after a wait on a pin it
// does not (the pin's edge is the region's time).
#[comptime]
fn region_lead(g: &mut Gen, h: &Header, slide: bool) {
    if g.isr {
        isr_region(g, h)
    }
    g.c = 0
    g.te = 0
    g.cte = 0
    g.lag_te = 0
    g.lag_set = false
    g.floor_set = false
    g.pinreg = false
    g.prev_set = false
    g.rfrom = g.img.len
    anchor(g)
    // the lead comes before the region's first statement that may have a
    // constraint point (walk_stmt): none when the region ends first
    g.lead_due = g.isr
    g.lead_slide = slide
}

// The region after a wait on a pin: its first constraint point comes no
// earlier than its program cycles after the wait (floor 0), as on PIO; in
// isr mode, where the pin is polled, half a poll earlier (floor -poll/2):
// the edge came, on average, that long before it was seen.
#[comptime]
pub fn region_pin(g: &mut Gen, h: &Header, floor: i32) {
    region_lead(g, h, false)
    g.floor = floor
    g.floor_set = true
    g.pinreg = true
}

#[comptime]
pub fn put_cycles(g: &Gen, m: &mut Msg, n: u32) {
    put_num(m, n as u64)
    put(m, if n == 1 { " cycle" } else { " cycles" })
}

// A constraint point at body time te: pads to its cycle, or refuses the
// body when the code before it is too long. what: the statement there.
#[comptime]
pub fn at_time(g: &mut Gen, h: &Header, b: &Body, sp: Span, what: &[u8]) {
    constrain(g, h, sp, what, false, 0)
}

// A join's constraint point (an if's end): nothing is live in the
// temporaries there, so in isr mode a long pad is a yield.
#[comptime]
pub fn at_join(g: &mut Gen, h: &Header, b: &Body, sp: Span, what: &[u8]) {
    constrain(g, h, sp, what, true, 0)
}

#[comptime]
fn constrain(g: &mut Gen, h: &Header, sp: Span, what: &[u8], join: bool, back: u32) {
    let w = want(g, g.te) as i32
    if !g.lag_set {
        g.lag = g.c as i32 - w
        g.lag_set = true
        g.lag_te = g.te
        if g.floor_set && g.lag < g.floor {
            g.lag = g.floor
            g.lag_te = 0
            pad_at(g, h, (w + g.lag - g.c as i32) as u32, join, back)
        }
    } else {
        let target = w + g.lag
        if (g.c as i32) > target && !g.probe && !g.scan {
            too_slow(g, h, sp, what, (g.c as i32 - target) as u32)
        }
        if (g.c as i32) < target {
            pad_at(g, h, (target - g.c as i32) as u32, join, back)
        }
    }
    // c is the region's lag and want(te) here: te - lag_te program cycles
    g.cte = g.te as i64 - g.lag_te as i64
    g.prev = sp
    g.prev_what = []
    put_txt(&mut g.prev_what, what)
    g.prev_te = g.te
    g.prev_set = true
}

#[comptime]
fn too_slow(g: &Gen, h: &Header, sp: Span, what: &[u8], over: u32) -> never {
    let have = want(g, g.te) - want(g, g.prev_te)
    var m = msg("too slow for the cpu engine at ")
    put_num(&mut m, g.hz)
    put(&mut m, " Hz: ")
    if g.last_wait != 0 {
        put(&mut m, "wait ")
        put_num(&mut m, g.last_wait as u64)
        put(&mut m, " cannot be met: ")
    }
    put(&mut m, what)
    put(&mut m, if g.last_wait != 0 { " after it comes " } else { " comes " })
    put_num(&mut m, (g.te - g.prev_te) as u64)
    put(&mut m, if g.te - g.prev_te == 1 { " program cycle (" } else { " program cycles (" })
    put_cycles(g, &mut m, have)
    put(&mut m, ") after ")
    put(&mut m, &g.prev_what)
    put(&mut m, if g.last_wait != 0 { " before it, and the cpu" } else { ", and the cpu" })
    put(&mut m, " engine's code between them takes ")
    put_cycles(g, &mut m, have + over)
    if g.last_wait != 0 {
        fail(g.last, &m)
    }
    fail(sp, &m)
}

// An event: a pin write's or read's instruction comes next, at its cycle.
#[comptime]
pub fn pin_event(g: &mut Gen, h: &Header, b: &Body, sp: Span, what: &[u8], read: bool) {
    if g.probe && !g.pf_set {
        g.pf_set = true
        g.pf_c = g.c
        g.pf_te = g.te
        g.pf_from = g.rfrom
    }
    at_time(g, h, b, sp, what)
    scan_event(g, sp)
    g.nevt += 1
    if g.ev.len() < MAX_EV {
        g.ev.push(Ev { at: g.img.len, rfrom: g.rfrom, cycles: g.c, te: g.te - g.vte, sp: sp, read: read,
            kind: if read { EV_READ } else { EV_WRITE }, want: g.c - g.vc, path: g.vpath, taken: false })
    }
}

// ---- registers ---------------------------------------------------------------

#[comptime]
pub fn take_reg(g: &mut Gen, h: &Header, sp: Span, high: bool, persist: bool) -> u8 {
    var r: u8 = NONE
    if high && g.free_hi.len() > 0 {
        r = g.free_hi[g.free_hi.len() - 1]
        let _ = g.free_hi.pop()
    } else if !high && g.free_lo.len() > 0 {
        r = g.free_lo[g.free_lo.len() - 1]
        let _ = g.free_lo.pop()
    } else if g.free_hi.len() > 0 {
        r = g.free_hi[g.free_hi.len() - 1]
        let _ = g.free_hi.pop()
    } else {
        fail(sp, &engine_msg(h, " needs more registers than the cpu engine has on this core"))
    }
    g.used = g.used | (1 as u32) << r
    if persist {
        g.persist.push(r)
    }
    r
}

#[comptime]
pub fn take_regs(g: &mut Gen, h: &Header, sp: Span, n: u8, high: bool) -> u8 {
    let r = take_reg(g, h, sp, high, true)
    var k: u8 = 1
    while k < n {
        let q = take_reg(g, h, sp, high, true)
        if q != r + k {
            fail(sp, &engine_msg(h, " needs more consecutive registers than the cpu engine has free here"))
        }
        k += 1
    }
    r
}

// ---- the walk ----------------------------------------------------------------

// The body to a routine: in isr mode when its scan (a walk as a burst,
// isr.mt's selection) or mote.toml says so, else as a burst.
#[comptime]
pub fn gen(h: &Header, b: &Body) -> Gen {
    if h.mode == 1 || CPU_TIMER_HZ == 0 {
        let s = walk(h, b, 0, 0, UNSET, UNSET)
        return s
    }
    let s = walk(h, b, 3, 0, UNSET, UNSET)
    let sel = choose_mode(h, &s)
    var g = walk(h, b, sel.mode, sel.poll, sel.gap_te, sel.pmin_te)
    g.sel = sel
    g
}

// One walk: mode 1 a burst, 2 isr mode, 3 the selection's scan (a burst
// that lets everything isr mode may take through); 0 a burst on a part
// without the isr mode's timer (no selection).
#[comptime]
fn walk(h: &Header, b: &Body, mode: u8, poll: u32, gap_te: u32, pmin_te: u32) -> Gen {
    var g = Gen {
        img: image(),
        fix: [],
        labs: [],
        ev: [],
        hz: core_hz() as u64,
        clk: if h.clock == 0 { core_hz() as u64 } else { h.clock as u64 },
        c: 0,
        te: 0,
        lag: 0,
        lag_set: false,
        lag_te: 0,
        cte: 0,
        rfrom: 0,
        last: h.sp,
        last_wait: 0,
        prev: h.sp,
        prev_te: 0,
        prev_set: false,
        prev_what: [],
        pk: [PK_K; 8],
        pv: [0; 8],
        pvl: [vnone(); 8],
        cur: [NONE; 8],
        mask: [NONE; 8],
        rd: [NONE; 8],
        st: [Strm { reg: NONE, nb: 0, count: 0, left: true, used: 0, rel: 0, cnt: NONE }; 4],
        vars: [vnone(); 8],
        vdepth: [0; 8],
        depth: 0,
        used: 0,
        persist: [],
        free_hi: [],
        free_lo: [],
        tails: [],
        start: 0,
        labx: [NOLAB; 4],
        vbits: [0; 8],
        togs: [],
        togr: [],
        room: [0; 4],
        inits: [],
        nevt: 0,
        exr: NONE,
        probe: false,
        pf_set: false,
        pf_c: 0,
        pf_te: 0,
        pf_from: 0,
        vpath: [],
        vc: 0,
        vte: 0,
        isr: false,
        ymin: 0,
        dts: [],
        ny: 0,
        nyx: 0,
        floor: 0,
        floor_set: false,
        deciding: false,
        sel: Sel { mode: 1, forced: h.mode != 0, gap: UNSET, gap_te: UNSET, at: h.sp, min: isa_isr_min(), why: if CPU_TIMER_HZ == 0 { WHY_TIMER } else { WHY_NONE }, why_sp: h.sp, why_n: 0, poll: 0, pmin_te: UNSET },
        lead_due: false,
        lead_slide: false,
        scan: mode == 3,
        gmin: UNSET,
        gmin_sp: h.sp,
        pmin: UNSET,
        pmin_sp: h.sp,
        ev_set: false,
        ev_te: 0,
        ev_from: 0,
        pinreg: false,
        fmark: false,
        fev: 0,
        fev_sp: h.sp,
    }
    for v in 0..b.vars.len() {
        g.vbits[v] = b.vars[v].bits
    }
    g.img.hz = core_hz()
    g.img.clock = h.clock
    g.img.cycles = b.cycles
    g.isr = mode == 2
    g.ymin = isa_yield_min()
    g.sel.poll = poll
    g.sel.gap_te = gap_te
    g.sel.pmin_te = pmin_te
    setup(&mut g, h, b)
    isa_init(&mut g, h)
    // the routine's first word jumps to its entry, emitted last, once the
    // registers it keeps are known
    let entry = label(&mut g, h)
    isa_jump(&mut g, h, entry)
    let start = label(&mut g, h)
    place(&mut g, start)
    isa_resume(&mut g, h, true)
    region(&mut g, h)
    walk_block(&mut g, h, b, b.top, 0)
    // a body that ends: stalls there for good
    let end = label(&mut g, h)
    place(&mut g, end)
    isa_stall(&mut g, h, ST_DONE, end)
    for k in 0..g.tails.len() {
        let t = g.tails[k]
        if g.isr {
            isr_tail(&mut g, h, b, t)
        } else {
            isa_tail(&mut g, h, b, t)
        }
    }
    place(&mut g, entry)
    isa_entry(&mut g, h)
    isa_exit(&mut g, h)
    if g.scan {
        return g
    }
    isa_resolve(&mut g, h)
    g.img.start = g.labs[start as usize]
    if g.isr {
        write_table(&mut g, h)
    }
    g
}

// The pin groups and streams from the header.
#[comptime]
fn setup(g: &mut Gen, h: &Header, b: &Body) {
    for k in 0..h.pins.len() {
        g.img.counts[k] = h.pins[k].count
        if h.pins[k].dir != Dir.In {
            g.img.drive = g.img.drive | (1 as u8) << k
        }
    }
    for k in 0..h.streams.len() {
        let s = &h.streams[k]
        if s.dir == Dir.In {
            if g.img.ins != NONE {
                var m = engine_msg(h, " has two in streams, ")
                put_name(&mut m, &h.streams[g.img.ins as usize].name)
                put(&mut m, " and ")
                put_name(&mut m, &s.name)
                put(&mut m, ": the cpu engine keeps one FIFO from the CPU, as a PIO state machine has one, so that a body runs on either engine")
                fail(s.sp, &m)
            }
            g.img.ins = k as u8
            if s.shift == Shift.Left {
                g.img.adj[k] = 32 - s.width
            }
        } else {
            if g.img.outs != NONE {
                var m = engine_msg(h, " has two out streams, ")
                put_name(&mut m, &h.streams[g.img.outs as usize].name)
                put(&mut m, " and ")
                put_name(&mut m, &s.name)
                put(&mut m, ": the cpu engine keeps one FIFO to the CPU, as a PIO state machine has one, so that a body runs on either engine")
                fail(s.sp, &m)
            }
            g.img.outs = k as u8
        }
        g.st[k].count = s.count
        g.st[k].left = s.shift == Shift.Left
        g.st[k].nb = (s.count + 7) / 8
        g.st[k].used = s.count
    }
}

#[comptime]
fn walk_block(g: &mut Gen, h: &Header, b: &Body, blk: Block, pass_s: u32) {
    g.depth += 1
    // where a loop pass's streams are shifted: after the last statement
    // that takes their bits (pass_s: the streams to shift, bit k)
    var lastuse: [i32; 4] = [-1; 4]
    for k in 0..4 {
        if (pass_s & (1 << k)) != 0 {
            lastuse[k] = last_use(g, b, blk, k as u8)
        }
    }
    for i in 0..blk.len as usize {
        let si = b.kids[blk.first as usize + i] as usize
        walk_stmt(g, h, b, si)
        for k in 0..4 {
            if lastuse[k] == i as i32 {
                normalize(g, h, k as u8, g.depth, b.stmts[si].sp)
            }
        }
    }
    // the block's variables go out of scope
    for v in 0..8 {
        if g.vdepth[v] == g.depth {
            g.vdepth[v] = 0
            if g.vars[v].kind == VK_BITS {
                g.vars[v] = vnone()
            }
        }
    }
    g.depth -= 1
}

#[comptime]
fn walk_stmt(g: &mut Gen, h: &Header, b: &Body, si: usize) {
    if g.lead_due && !g.deciding && needs_lead(b, si) {
        g.lead_due = false
        isr_lead(g, h, g.lead_slide)
    }
    if g.isr && !g.deciding && (g.lag_set || g.floor_set) && has_event(b, si) {
        decide(g, h, b, si)
    }
    walk_stmt_body(g, h, b, si)
}

// In isr mode, before a statement with a pin event: the statement walked
// once without keeping what it emits, to find its event's cycle and the
// pad before it; a pad of ymin or more becomes a yield before the
// statement, so that nothing it computes for the event is lost.
#[comptime]
fn decide(g: &mut Gen, h: &Header, b: &Body, si: usize) {
    isr_spill(g, h)
    let s = snap(g)
    g.probe = true
    g.pf_set = false
    g.deciding = true
    walk_stmt_body(g, h, b, si)
    let set = g.pf_set
    let pc = g.pf_c as i32
    let pte = g.pf_te
    let same = g.pf_from == s.rfrom
    g = s
    if !set || !same {
        return
    }
    let w = want(g, pte) as i32
    var lag = g.lag
    var lte = g.lag_te
    if !g.lag_set {
        lte = if pc - w < g.floor { 0 } else { pte }
        lag = if pc - w < g.floor { g.floor } else { pc - w }
    }
    let target = w + lag
    if target - pc < g.ymin as i32 {
        return
    }
    let ex = wexact(g, pte) as i64 + lag as i64 * 65536 - (pc - g.c as i32) as i64 * 65536
    yield_to(g, h, ex as u64, (target - (pc - g.c as i32)) as u32, pte as i64 - lte as i64)
}

#[comptime]
fn walk_stmt_body(g: &mut Gen, h: &Header, b: &Body, si: usize) {
    let st = &b.stmts[si]
    match st.s {
        S.Let(v, e) => {
            g.vdepth[v as usize] = g.depth
            if let E.Next(s, n) = b.exprs[e as usize].e {
                let at = take_bits(g, h, b, s, n, st.sp)
                g.vars[v as usize] = at
            } else {
                assign_var(g, h, b, v, e, st.sp)
            }
            g.te += 1
        }
        S.Set(Place.Var(v), e) => {
            assign_var(g, h, b, v, e, st.sp)
            g.te += 1
        }
        S.Set(Place.Pins(gr), e) => {
            pin_write(g, h, b, gr, e, st.sp)
            g.te += 1
        }
        S.Push(s, e, n) => {
            push_bits(g, h, b, s, e, n, st.sp)
            g.te += 1
        }
        S.Wait(n, _) => {
            g.te += n
            g.last = st.sp
            g.last_wait = n
            return
        }
        S.WaitPin(gr, level) => {
            if g.isr {
                // polled from the timer: a step every poll period
                isr_spill(g, h)
                let k = dt_index(g, h, g.sel.poll as i64 * 65536, true, 0)
                isa_wait_pin_isr(g, h, gr, level, k, st.sp)
                region_pin(g, h, 0 - (g.sel.poll / 2) as i32)
            } else {
                isa_wait_pin(g, h, gr, level, st.sp)
                region_pin(g, h, 0)
            }
        }
        S.WaitIrq(n) => {
            if g.isr || g.scan {
                // polled from the timer: the flag comes from another program
                // in isr mode or from the CPU (irq_set)
                isr_spill(g, h)
                let pw = if g.sel.poll > 2 * g.ymin { g.sel.poll } else { 2 * g.ymin }
                let k = dt_index(g, h, pw as i64 * 65536, true, 0)
                isa_wait_irq(g, h, n, k, st.sp)
            } else {
                // a burst stalls (ST_IRQ) until the CPU raises the flag
                isa_wait_irq(g, h, n, NONE, st.sp)
            }
            region(g, h)
        }
        S.Irq(op, n) => {
            isa_irq(g, h, op, n, st.sp)
            if op == IrqOp.Wait {
                region(g, h)
            } else {
                g.te += 1
            }
        }
        S.Loop(blk) => forever(g, h, b, blk, st.sp),
        S.Repeat(n, blk) => counted(g, h, b, n, blk, st.sp),
        S.If(c, t, e) => branch(g, h, b, c, t, e, st.sp),
        S.Asm(_, _) => {
            var m = engine_msg(h, ": asm { } is pioasm, which only the PIO engine runs: give the program to it with [program.")
            put(&mut m, &h.name)
            put(&mut m, "] engine = \"pio\" on a part whose CAPS.programs is \"pio\" (the RP2040, the RP2350); the cpu engine has no raw form")
            fail(st.sp, &m)
        }
    }
    g.last_wait = 0
    g.last = st.sp
}

// ---- streams -----------------------------------------------------------------

// The bits of in stream s a block takes on any way through it, or 0xFFFF
// when two ways take different counts.
#[comptime]
pub fn bits_in(b: &Body, blk: Block, s: u8, out: bool) -> u32 {
    var n: u32 = 0
    for i in 0..blk.len as usize {
        let st = &b.stmts[b.kids[blk.first as usize + i] as usize]
        var k: u32 = 0
        match st.s {
            S.Let(_, e) => { k = expr_bits(b, e, s) }
            S.Set(_, e) => { k = expr_bits(b, e, s) }
            S.Push(t, e, nb) => {
                if out {
                    if t == s {
                        k = nb as u32
                    }
                } else {
                    k = expr_bits(b, e, s)
                }
            }
            S.Repeat(c, inner) => {
                let x = bits_in(b, inner, s, out)
                k = if x == 0xFFFF { x } else { x * c }
            }
            S.Loop(inner) => {
                let x = bits_in(b, inner, s, out)
                k = if x == 0 { 0 } else { 0xFFFF }
            }
            S.If(c, t, e) => {
                let x = bits_in(b, t, s, out)
                let y = bits_in(b, e, s, out)
                k = if x != y { 0xFFFF } else { x }
                if !out {
                    k = if k == 0xFFFF { k } else { k + expr_bits(b, c, s) }
                }
            }
            _ => {}
        }
        if k == 0xFFFF || n == 0xFFFF {
            n = 0xFFFF
        } else {
            n += k
        }
    }
    n
}

#[comptime]
fn expr_bits(b: &Body, e: u16, s: u8) -> u32 {
    match b.exprs[e as usize].e {
        E.Next(t, n) => if t == s { n as u32 } else { 0 },
        E.Unary(_, a) => expr_bits(b, a, s),
        E.Binary(_, x, y) => expr_bits(b, x, s) + expr_bits(b, y, s),
        _ => 0,
    }
}

// Does statement si read stream s's bits: a next() of it, or a variable a
// `let v = s.next(n)` of the block bound?
#[comptime]
fn reads_stream(b: &Body, si: usize, s: u8, vs: u32) -> bool {
    let st = &b.stmts[si]
    match st.s {
        S.Let(_, e) => expr_reads(b, e, s, vs),
        S.Set(_, e) => expr_reads(b, e, s, vs),
        S.Push(_, e, _) => expr_reads(b, e, s, vs),
        S.Repeat(_, blk) => block_reads(b, blk, s, vs),
        S.Loop(blk) => block_reads(b, blk, s, vs),
        S.If(c, t, e) => expr_reads(b, c, s, vs) || block_reads(b, t, s, vs) || block_reads(b, e, s, vs),
        _ => false,
    }
}

#[comptime]
fn block_reads(b: &Body, blk: Block, s: u8, vs: u32) -> bool {
    for i in 0..blk.len as usize {
        if reads_stream(b, b.kids[blk.first as usize + i] as usize, s, vs) {
            return true
        }
    }
    false
}

#[comptime]
fn expr_reads(b: &Body, e: u16, s: u8, vs: u32) -> bool {
    match b.exprs[e as usize].e {
        E.Next(t, _) => t == s,
        E.Var(v) => (vs & (1 << v)) != 0,
        E.Unary(_, a) => expr_reads(b, a, s, vs),
        E.Binary(_, x, y) => expr_reads(b, x, s, vs) || expr_reads(b, y, s, vs),
        _ => false,
    }
}

// The index in blk of the last statement that reads in stream s's bits.
#[comptime]
fn last_use(g: &Gen, b: &Body, blk: Block, s: u8) -> i32 {
    var vs: u32 = 0
    for i in 0..blk.len as usize {
        let st = &b.stmts[b.kids[blk.first as usize + i] as usize]
        if let S.Let(v, e) = st.s {
            if let E.Next(t, _) = b.exprs[e as usize].e {
                if t == s {
                    vs = vs | 1 << v
                }
            }
        }
    }
    var last: i32 = -1
    for i in 0..blk.len as usize {
        if reads_stream(b, b.kids[blk.first as usize + i] as usize, s, vs) {
            last = i as i32
        }
    }
    last
}

// next(n) of in stream s: its bits where they are, taking a word first
// when the current one is used up.
#[comptime]
fn take_bits(g: &mut Gen, h: &Header, b: &Body, s: u8, n: u8, sp: Span) -> Val {
    let k = s as usize
    if g.st[k].reg == NONE {
        g.st[k].reg = isa_word_reg(g, h, g.st[k].nb, sp)
    }
    if g.st[k].used == g.st[k].count {
        pull_inline(g, h, b, s, sp)
    }
    if g.st[k].used + n > g.st[k].count {
        var m = engine_msg(h, " takes ")
        put_num(&mut m, n as u64)
        put(&mut m, " bits of ")
        put_name(&mut m, &h.streams[k].name)
        put(&mut m, " where its word has ")
        put_num(&mut m, (g.st[k].count - g.st[k].used) as u64)
        put(&mut m, " left: the cpu engine takes a stream's bits from one word at a time")
        fail(sp, &m)
    }
    let v = vbits(s, g.st[k].rel, n)
    g.st[k].used += n
    g.st[k].rel += n
    v
}

// The register shifted by the bits taken since it last was: the next
// bit at offset 0 again. Variables still bound to its bits are copied out
// first, when still in scope.
#[comptime]
pub fn normalize(g: &mut Gen, h: &Header, s: u8, dead: u8, sp: Span) {
    let k = s as usize
    if g.st[k].rel == 0 {
        return
    }
    if h.streams[k].dir == Dir.In {
        for v in 0..8 {
            if g.vars[v].kind == VK_BITS && g.vars[v].s == s {
                if g.vdepth[v] != 0 && g.vdepth[v] < dead {
                    materialize_var(g, h, v as u8, sp)
                } else {
                    g.vars[v] = vnone()
                }
            }
        }
    }
    isa_shift(g, h, s, g.st[k].rel, sp)
    g.st[k].rel = 0
}

#[comptime]
fn materialize_var(g: &mut Gen, h: &Header, v: u8, sp: Span) {
    let x = g.vars[v as usize]
    let d = var_reg(g, h, v, sp)
    isa_move(g, h, d, x, sp)
    g.vars[v as usize] = d
}

// A word of in stream s, here in the code (outside the count: a new
// region follows).
#[comptime]
fn pull_inline(g: &mut Gen, h: &Header, b: &Body, s: u8, sp: Span) {
    let k = s as usize
    for v in 0..8 {
        if g.vars[v].kind == VK_BITS && g.vars[v].s == s && g.vdepth[v] != 0 {
            materialize_var(g, h, v as u8, sp)
        }
    }
    let lab = label(g, h)
    place(g, lab)
    isa_pull(g, h, s, lab)
    g.st[k].used = 0
    g.st[k].rel = 0
    region(g, h)
}

// push(e, n) of out stream s: e's low n bits into the word, given to the
// FIFO when the word is full.
#[comptime]
fn push_bits(g: &mut Gen, h: &Header, b: &Body, s: u8, e: u16, n: u8, sp: Span) {
    let k = s as usize
    if g.st[k].reg == NONE {
        g.st[k].reg = isa_word_reg(g, h, g.st[k].nb, sp)
    }
    if g.st[k].used == g.st[k].count {
        g.st[k].used = 0
    }
    if g.st[k].used + n > g.st[k].count {
        var m = engine_msg(h, " pushes ")
        put_num(&mut m, n as u64)
        put(&mut m, " bits to ")
        put_name(&mut m, &h.streams[k].name)
        put(&mut m, " where its word has room for ")
        put_num(&mut m, (g.st[k].count - g.st[k].used) as u64)
        put(&mut m, ": the cpu engine gives a stream's bits one word at a time")
        fail(sp, &m)
    }
    let v = value(g, h, b, e, sp)
    isa_put_bits(g, h, s, v, n, sp)
    g.st[k].used += n
    g.st[k].rel += n
    if g.st[k].used == g.st[k].count && g.st[k].cnt == NONE {
        let lab = label(g, h)
        place(g, lab)
        isa_push_word(g, h, s, lab)
        g.st[k].rel = 0
        g.st[k].used = 0     // given: not again at the pass's end
        region(g, h)
    }
}

// ---- values ------------------------------------------------------------------

#[comptime]
pub fn var_reg(g: &mut Gen, h: &Header, v: u8, sp: Span) -> Val {
    let x = g.vars[v as usize]
    if x.kind == VK_REG {
        return x
    }
    let r = isa_var_reg(g, h, v, sp)
    g.vars[v as usize] = r
    r
}

#[comptime]
fn assign_var(g: &mut Gen, h: &Header, b: &Body, v: u8, e: u16, sp: Span) {
    let x = value(g, h, b, e, sp)
    // the variable's own register, which x may be: copy x first
    let d = var_reg(g, h, v, sp)
    isa_move(g, h, d, x, sp)
}

// An expression's value, where it is (a constant, a variable's register,
// a stream's bits) or computed into a temporary register.
#[comptime]
pub fn value(g: &mut Gen, h: &Header, b: &Body, e: u16, sp: Span) -> Val {
    let x = &b.exprs[e as usize]
    match x.e {
        E.Int(c) => vconst(c),
        E.Var(v) => {
            let y = g.vars[v as usize]
            if y.kind == VK_NONE {
                var_reg(g, h, v, sp)
            } else {
                y
            }
        }
        E.Next(s, n) => take_bits(g, h, b, s, n, x.sp),
        E.Pin(gr) => isa_pin_read(g, h, b, gr, x.sp),
        E.Unary(op, a) => {
            let y = value(g, h, b, a, sp)
            isa_unary(g, h, op, y, x.sp)
        }
        E.Binary(op, l, r) => {
            let y = value(g, h, b, l, sp)
            let z = value(g, h, b, r, sp)
            isa_binary(g, h, op, y, z, x.sp)
        }
    }
}

// ---- pins --------------------------------------------------------------------

#[comptime]
fn pin_write(g: &mut Gen, h: &Header, b: &Body, gr: u8, e: u16, sp: Span) {
    let v = value(g, h, b, e, sp)
    if v.kind != VK_CONST && h.pins[gr as usize].count != 1 {
        // the value's low bits shifted to the group's first pin, the
        // toggle from what the group holds (isa_pin_write_wide)
        isa_pin_write_wide(g, h, b, gr, v, sp)
        return
    }
    isa_pin_write(g, h, b, gr, v, sp)
}

// ---- control -----------------------------------------------------------------

#[comptime]
fn loop_streams(g: &mut Gen, h: &Header, b: &Body, blk: Block, sp: Span, word: bool) -> u32 {
    var mask: u32 = 0
    for k in 0..h.streams.len() {
        let out = h.streams[k].dir == Dir.Out
        let n = bits_in(b, blk, k as u8, out)
        if n == 0 {
            continue
        }
        if n == 0xFFFF {
            var m = engine_msg(h, ": the ways through this loop take different numbers of bits from ")
            put_name(&mut m, &h.streams[k].name)
            put(&mut m, "; the cpu engine needs a loop pass to take the same bits every time")
            fail(sp, &m)
        }
        mask = mask | 1 << k
    }
    mask
}

// A loop's way in. The head needs no cycle of its own (see back_edge), but
// it must come early enough for the code before the pass's first pin event:
// the pass is walked once without keeping what it emits (probe), which
// finds that event's earliest cycle, and the way in is padded so that the
// head comes as early as that allows against its ideal cycle, and no
// earlier: what is left of the pass is the back edge's.
#[comptime]
fn probe_start(g: &mut Gen) -> Gen {
    let s = snap(g)
    g.probe = true
    g.pf_set = false
    s
}

#[comptime]
fn probe_end(g: &mut Gen, h: &Header, s: Gen, c0: u32, te0: u32) {
    let set = g.pf_set
    let pc = g.pf_c
    let pte = g.pf_te
    let same = g.pf_from == s.rfrom
    g = s
    // in isr mode the pass's first event has a yield before it, inside the
    // pass: nothing to pad on the way in
    if !set || !same || g.isr || (!g.lag_set && !g.floor_set) {
        return
    }
    // a region after a wait on a pin whose first constraint point is in
    // the pass: the lag that point will take, its floor at least
    var lag = g.lag
    if !g.lag_set {
        lag = pc as i32 - want(g, pte) as i32
        if lag < g.floor {
            lag = g.floor
        }
    }
    let ideal = want(g, te0) as i32 + lag
    var d = pc as i32 - c0 as i32 - (want(g, pte) as i32 - want(g, te0) as i32)
    if d < 0 {
        d = 0
    }
    let target = ideal - d
    if target > g.c as i32 {
        pad_to(g, h, (target - g.c as i32) as u32, target as u64 * 65536, g.cte)
    }
}

// A forever loop. A pass that takes bits of a stream takes a whole share
// of its word (count / bits passes a word): its head takes the next word
// when the last share is used, from a pass counter (one pass a word: every
// pass). The register is shifted after the pass's last use of its bits.
#[comptime]
fn forever(g: &mut Gen, h: &Header, b: &Body, blk: Block, sp: Span) {
    if !stalls(b, blk) && !g.isr && !g.scan {
        fail(sp, &engine_msg(h, " would hold the CPU for ever on the cpu engine: this loop never waits for the CPU (a stream's next() or push(), irq wait N or wait irq N), and the engine runs a body with interrupts masked from one such wait to the next"))
    }
    let sm = loop_streams(g, h, b, blk, sp, true)
    var word: u32 = 0
    var inline = false
    for k in 0..4 {
        if (sm & (1 << k)) == 0 {
            continue
        }
        let out = h.streams[k].dir == Dir.Out
        let n = bits_in(b, blk, k as u8, out)
        let c = g.st[k].count as u32
        if c % n != 0 || g.st[k].used != g.st[k].count {
            var m = engine_msg(h, ": a pass of this loop ")
            put(&mut m, if out { "gives " } else { "takes " })
            put_num(&mut m, n as u64)
            put(&mut m, " bits of ")
            put_name(&mut m, &h.streams[k].name)
            put(&mut m, ", whose words have ")
            put_num(&mut m, c as u64)
            put(&mut m, "; the cpu engine needs each pass to take a whole share of a word, from the word's start")
            fail(sp, &m)
        }
        if g.st[k].reg == NONE {
            g.st[k].reg = isa_word_reg(g, h, g.st[k].nb, sp)
        }
        if c / n > 1 {
            g.st[k].cnt = isa_counter(g, h, sp)
            let first = if out { c / n } else { 1 }
            g.inits.push(g.st[k].cnt as u16 | (first as u16) << 8)
            word = word | 1 << k
        } else if !out {
            inline = true
        }
    }
    loop_pins(g, h, b, blk, sp)
    if !inline {
        let c0 = g.c
        let te0 = g.te
        let s = probe_start(g)
        forever_pass(g, h, b, blk, sp, sm, word, inline)
        probe_end(g, h, s, c0, te0)
    }
    forever_pass(g, h, b, blk, sp, sm, word, inline)
}

#[comptime]
fn forever_pass(g: &mut Gen, h: &Header, b: &Body, blk: Block, sp: Span, sm: u32, word: u32, inline: bool) {
    let head = label(g, h)
    place(g, head)
    anchor(g)
    var c_head = g.c
    var te_head = g.te
    var cte_head = g.cte
    // in streams: the pull (a new region: the head is after it), or the
    // counter's test
    for k in 0..4 {
        if (sm & (1 << k)) == 0 || h.streams[k].dir == Dir.Out {
            continue
        }
        if (word & (1 << k)) == 0 {
            pull_inline(g, h, b, k as u8, sp)
            c_head = g.c
            te_head = g.te
            cte_head = g.cte
            anchor(g)
        } else {
            let pull = label(g, h)
            let back = label(g, h)
            isa_count_down(g, h, g.st[k].cnt, pull)
            place(g, back)
            let n = bits_in(b, blk, k as u8, false)
            if !g.probe {
                g.tails.push(Tail { lab: pull, back: back, s: k as u8, passes: (g.st[k].count as u32 / n) as u8, out: false, c: g.c, cte: g.cte })
            }
            g.st[k].used = 0
        }
    }
    for k in 0..4 {
        if (sm & (1 << k)) != 0 && h.streams[k].dir == Dir.Out {
            g.st[k].used = 0
            g.st[k].rel = 0
            if (word & (1 << k)) != 0 {
                let n = bits_in(b, blk, k as u8, true)
                isa_make_room(g, h, k as u8, n as u8, sp)
            }
        }
    }
    let rfrom_head = g.rfrom
    let pk = g.pk
    let pv = g.pv
    let ny_head = g.ny
    let nyx_head = g.nyx
    let fm = mark_pass(g)
    walk_block(g, h, b, blk, sm & ~out_mask(h))
    // out streams: the word given at the pass's end
    for k in 0..4 {
        if (sm & (1 << k)) != 0 && h.streams[k].dir == Dir.Out {
            if (word & (1 << k)) == 0 {
                // a word filled by the pass and not given yet (a push or a
                // counted loop inside gives it as soon as it is full)
                if g.st[k].used == g.st[k].count {
                    let lab = label(g, h)
                    place(g, lab)
                    isa_push_word(g, h, k as u8, lab)
                    region(g, h)
                }
            } else {
                let push = label(g, h)
                let back = label(g, h)
                isa_count_down(g, h, g.st[k].cnt, push)
                place(g, back)
                let n = bits_in(b, blk, k as u8, true)
                if !g.probe {
                    g.tails.push(Tail { lab: push, back: back, s: k as u8, passes: (g.st[k].count as u32 / n) as u8, out: true, c: g.c, cte: g.cte })
                }
            }
        }
    }
    g.room = [0; 4]
    back_pins(g, h, pk, pv, sp)
    // the back edge, at the next pass's head (free: a forever loop's pass
    // is its body)
    end_pass(g, fm, te_head, rfrom_head, !inline)
    let moving = dynamic(g, h, sp, ny_head, nyx_head, rfrom_head, inline)
    if !moving {
        back_edge(g, h, b, c_head, te_head, cte_head, rfrom_head, isa_jump_cycles(), sp)
    }
    if moving {
        // the anchor moves on by the pass (isr.mt)
        let k = dt_index(g, h, wexact(g, g.te - te_head) as i64, false, (g.te - te_head) as i64)
        isa_set_slot(g, h, SL_ADV, k)
    }
    isa_jump(g, h, head)
    if g.rfrom == rfrom_head && !moving {
        pass_entry(g, sp, g.c - g.vc)
    }
}

// The selection's scan of a loop pass (isr.mt): its first pin event is
// marked at its head, and at the back edge the gap from the pass's last
// event round to the next pass's first is one more gap. Returns whether
// a pass around this one looked for its first event already.
#[comptime]
fn mark_pass(g: &mut Gen) -> bool {
    let fm = g.fmark
    g.fmark = true
    fm
}

#[comptime]
fn end_pass(g: &mut Gen, fm: bool, te_head: u32, rfrom_head: u16, wraps: bool) {
    if !g.fmark && wraps && g.ev_set && g.ev_from == g.rfrom && g.rfrom == rfrom_head {
        scan_gap(g, g.te - g.ev_te + g.fev - te_head, g.fev_sp)
    }
    if g.fmark {
        g.fmark = fm      // no event in the pass: the outer pass still looks
    }
}

// In isr mode, a loop whose pass yields, in the region of its head: each
// pass moves the anchor on by the pass at the back edge, so the walk's one
// pass times every pass. Every way through such a pass must yield.
#[comptime]
fn dynamic(g: &Gen, h: &Header, sp: Span, ny_head: u32, nyx_head: u32, rfrom_head: u16, inline: bool) -> bool {
    if !g.isr || inline || g.rfrom != rfrom_head || g.nyx == nyx_head {
        return false
    }
    if g.ny == ny_head && !g.probe {
        fail(sp, &engine_msg(h, ": in isr mode on the cpu engine, every way through this loop's pass must wait for the timer, or none"))
    }
    true
}

#[comptime]
fn out_mask(h: &Header) -> u32 {
    var m: u32 = 0
    for k in 0..h.streams.len() {
        if h.streams[k].dir == Dir.Out {
            m = m | 1 << k
        }
    }
    m
}

// The pad before a loop's jump back (of jc cycles), so that the pass takes
// exactly its body's cycles: the head is then reached as early or late
// against its ideal cycle on every pass as on the way in, so the pads
// inside the pass put every pass's events on their cycles. In a region
// that began inside the pass, the timing is that region's.
#[comptime]
fn back_edge(g: &mut Gen, h: &Header, b: &Body, c_head: u32, te_head: u32, cte_head: i64, rfrom_head: u16, jc: u32, sp: Span) {
    if g.rfrom != rfrom_head || g.probe {
        return
    }
    let target = c_head + want(g, g.te) - want(g, te_head)
    if g.c + jc > target {
        if g.scan {
            return
        }
        too_slow(g, h, sp, "the loop's next pass", g.c + jc - target)
    }
    pad_to(g, h, target - g.c - jc, c_head as u64 * 65536 + wexact(g, g.te) - wexact(g, te_head) - jc as u64 * 65536,
        cte_head + (g.te - te_head) as i64)
}

// A counted loop: a counter, the pass, and a decrement and branch back,
// which take the pass's one cycle for its jump (the cost model's 1 + N ×
// (block + 1)).
#[comptime]
fn counted(g: &mut Gen, h: &Header, b: &Body, n: u32, blk: Block, sp: Span) {
    let sm = loop_streams(g, h, b, blk, sp, false)
    var used: [u8; 4] = [0; 4]
    for k in 0..4 {
        if (sm & (1 << k)) == 0 {
            continue
        }
        let out = h.streams[k].dir == Dir.Out
        let per = bits_in(b, blk, k as u8, out)
        if g.st[k].used == g.st[k].count && !out {
            pull_inline(g, h, b, k as u8, sp)
        }
        if g.st[k].used == g.st[k].count && out {
            g.st[k].used = 0
        }
        if g.st[k].used as u32 + per * n > g.st[k].count as u32 {
            var m = engine_msg(h, ": this loop ")
            put(&mut m, if out { "gives " } else { "takes " })
            put_num(&mut m, (per * n) as u64)
            put(&mut m, " bits of ")
            put_name(&mut m, &h.streams[k].name)
            put(&mut m, " where its word has ")
            put_num(&mut m, (g.st[k].count - g.st[k].used) as u64)
            put(&mut m, " left: the cpu engine needs a counted loop to keep to one word")
            fail(sp, &m)
        }
        if g.st[k].reg == NONE {
            g.st[k].reg = isa_word_reg(g, h, g.st[k].nb, sp)
        }
        normalize(g, h, k as u8, 0xFF, sp)
        used[k] = g.st[k].used
    }
    let cnt = isa_counter(g, h, sp)
    isa_set_counter(g, h, cnt, n, sp)
    g.te += 1
    loop_pins(g, h, b, blk, sp)
    let c0 = g.c
    let te0 = g.te
    let s = probe_start(g)
    let _ = counted_pass(g, h, b, blk, sp, sm, cnt)
    probe_end(g, h, s, c0, te0)
    let c_pre = g.c
    let te_pre = g.te
    let cte_pre = g.cte
    let rfrom_pre = g.rfrom
    let moving = counted_pass(g, h, b, blk, sp, sm, cnt)
    // the other passes take what this one did (or, yielding, move the
    // anchor on by as much)
    if g.rfrom == rfrom_pre && !moving {
        g.c += (n - 1) * (g.c - c_pre)
        g.te += (n - 1) * (g.te - te_pre)
        g.cte += (n - 1) as i64 * (g.cte - cte_pre)
    } else if !moving {
        region(g, h)
    }
    // after the last pass the branch falls through, a cycle earlier
    g.c -= isa_loop_exit_saving()
    if moving {
        isa_set_slot(g, h, SL_ADV, 0)    // the last pass moves nothing on
    }
    anchor(g)
    for k in 0..4 {
        if (sm & (1 << k)) != 0 {
            g.st[k].rel = 0
            let out = h.streams[k].dir == Dir.Out
            g.st[k].used = used[k] + (bits_in(b, blk, k as u8, out) * n) as u8
            if out && g.st[k].used == g.st[k].count {
                let lab = label(g, h)
                place(g, lab)
                isa_push_word(g, h, k as u8, lab)
                g.st[k].used = 0
                region(g, h)
            }
        }
    }
}

#[comptime]
fn counted_pass(g: &mut Gen, h: &Header, b: &Body, blk: Block, sp: Span, sm: u32, cnt: u8) -> bool {
    let head = label(g, h)
    place(g, head)
    anchor(g)
    let c_head = g.c
    let te_head = g.te
    let cte_head = g.cte
    for k in 0..4 {
        if (sm & (1 << k)) != 0 && h.streams[k].dir == Dir.Out {
            let per = bits_in(b, blk, k as u8, true)
            g.st[k].rel = 0
            isa_make_room(g, h, k as u8, per as u8, sp)
        }
    }
    let rfrom_head = g.rfrom
    let pk = g.pk
    let pv = g.pv
    let ny_head = g.ny
    let nyx_head = g.nyx
    let fm = mark_pass(g)
    walk_block(g, h, b, blk, sm & ~out_mask(h))
    g.room = [0; 4]
    back_pins(g, h, pk, pv, sp)
    g.te += 1
    end_pass(g, fm, te_head, rfrom_head, true)
    let moving = dynamic(g, h, sp, ny_head, nyx_head, rfrom_head, false)
    if !moving {
        back_edge(g, h, b, c_head, te_head, cte_head, rfrom_head, isa_loop_cycles(), sp)
    }
    if moving {
        let k = dt_index(g, h, wexact(g, g.te - te_head) as i64, false, (g.te - te_head) as i64)
        isa_set_slot(g, h, SL_ADV, k)
    }
    isa_loop(g, h, cnt, head)
    if g.rfrom == rfrom_head && !moving {
        pass_entry(g, sp, g.c - g.vc)
    }
    moving
}

// A copy of the walker (to probe with and go back to).
#[comptime]
fn snap(g: &Gen) -> Gen {
    Gen {
        img: g.img, fix: g.fix, labs: g.labs, ev: g.ev, hz: g.hz, clk: g.clk, c: g.c, te: g.te,
        lag: g.lag, lag_set: g.lag_set, lag_te: g.lag_te, cte: g.cte, rfrom: g.rfrom, last: g.last, last_wait: g.last_wait,
        prev: g.prev, prev_te: g.prev_te, prev_set: g.prev_set, prev_what: g.prev_what, pk: g.pk,
        pv: g.pv, pvl: g.pvl, cur: g.cur, mask: g.mask, rd: g.rd, st: g.st, vars: g.vars, vdepth: g.vdepth,
        depth: g.depth, used: g.used, persist: g.persist, free_hi: g.free_hi, free_lo: g.free_lo,
        tails: g.tails, start: g.start, labx: g.labx, vbits: g.vbits, togs: g.togs, togr: g.togr,
        room: g.room, inits: g.inits, nevt: g.nevt, exr: g.exr, probe: g.probe, pf_set: g.pf_set,
        pf_c: g.pf_c, pf_te: g.pf_te, pf_from: g.pf_from, vpath: g.vpath, vc: g.vc, vte: g.vte,
        isr: g.isr, ymin: g.ymin, dts: g.dts, ny: g.ny, nyx: g.nyx, floor: g.floor, floor_set: g.floor_set,
        deciding: g.deciding, sel: g.sel, lead_due: g.lead_due, lead_slide: g.lead_slide, scan: g.scan, gmin: g.gmin, gmin_sp: g.gmin_sp, pmin: g.pmin,
        pmin_sp: g.pmin_sp, ev_set: g.ev_set, ev_te: g.ev_te, ev_from: g.ev_from, pinreg: g.pinreg,
        fmark: g.fmark, fev: g.fev, fev_sp: g.fev_sp,
    }
}

// An if: the test (a constraint point), the branch to the else part when
// it fails, the then part, a jump to the join; each part pads to the
// join's cycle on its own path, so the code after the join keeps the
// region's lag on both. The cost model's 2 + the part taken: the test's
// cycle, the join's.
#[comptime]
fn branch(g: &mut Gen, h: &Header, b: &Body, c: u16, t: Block, e: Block, sp: Span) {
    let cond = isa_cond(g, h, b, c, sp)
    let other = label(g, h)
    let join = label(g, h)
    let te0 = g.te
    isa_branch_false(g, h, cond, other)
    let c0 = g.c
    let cte0 = g.cte
    let vp = g.vpath
    let rfrom = g.rfrom
    let pk = g.pk
    let pv = g.pv
    let pvl = g.pvl
    let st0 = g.st
    let vc0 = g.vc
    let vte0 = g.vte
    let ny0 = g.ny
    let nyx0 = g.nyx
    g.te += 1
    walk_block(g, h, b, t, 0)
    g.te += 1
    let jc = isa_jump_cycles()
    let same_t = g.rfrom == rfrom
    if same_t {
        g.c += jc
        constrain(g, h, sp, "the end of the if", true, jc)
        g.c -= jc
    }
    let ny_t = g.ny
    let nyx_t = g.nyx
    isa_jump(g, h, join)
    let pk_t = g.pk
    let pv_t = g.pv
    let pvl_t = g.pvl
    // the else part: from the test, the branch taken
    place(g, other)
    g.c = c0 + isa_branch_taken_extra()
    g.cte = cte0
    g.te = te0 + 1
    g.rfrom = rfrom
    g.pk = pk
    g.pv = pv
    g.pvl = pvl
    g.st = st0
    g.vpath = vp
    g.vc = vc0
    g.vte = vte0
    g.ny = ny0
    g.nyx = nyx0
    walk_block(g, h, b, e, 0)
    g.te += 1
    let same_e = g.rfrom == rfrom
    if same_e {
        at_join(g, h, b, sp, "the end of the if")
    }
    if ny_t < g.ny {
        g.ny = ny_t
    }
    if nyx_t > g.nyx {
        g.nyx = nyx_t
    }
    place(g, join)
    for k in 0..8 {
        let agree = (pk_t[k] == PK_K && g.pk[k] == PK_K && pv_t[k] == g.pv[k]) ||
            (pk_t[k] == PK_D && g.pk[k] == PK_D)
        if !agree {
            g.pk[k] = PK_U
        }
    }
    if !same_t || !same_e {
        region(g, h)
    }
}

// Before a loop's head: a driven group whose value a pass may leave other
// than it found it is kept in its register (state D) from here on, so the
// head finds it the same on the way in and on the way back.
#[comptime]
fn loop_pins(g: &mut Gen, h: &Header, b: &Body, blk: Block, sp: Span) {
    for k in 0..h.pins.len() {
        if h.pins[k].dir == Dir.In || !writes_group(b, blk, k as u8) {
            continue
        }
        if g.pk[k] == PK_K && last_write(b, blk, k as u8) == g.pv[k] as u64 {
            continue
        }
        to_d(g, h, k as u8, sp)
    }
}

// At the back edge: what the head found.
#[comptime]
fn back_pins(g: &mut Gen, h: &Header, pk: [u8; 8], pv: [u32; 8], sp: Span) {
    for k in 0..h.pins.len() {
        if h.pins[k].dir == Dir.In {
            continue
        }
        if pk[k] == PK_D {
            to_d(g, h, k as u8, sp)
            continue
        }
        if g.pk[k] == PK_K && g.pv[k] == pv[k] {
            continue
        }
        var m = engine_msg(h, " leaves ")
        put_name(&mut m, &h.pins[k].name)
        put(&mut m, " at the end of this loop's pass with a value the cpu engine cannot tell from its value at the pass's start")
        fail(sp, &m)
    }
}

#[comptime]
fn writes_group(b: &Body, blk: Block, gr: u8) -> bool {
    for i in 0..blk.len as usize {
        let st = &b.stmts[b.kids[blk.first as usize + i] as usize]
        match st.s {
            S.Set(Place.Pins(x), _) => {
                if x == gr {
                    return true
                }
            }
            S.Loop(inner) => {
                if writes_group(b, inner, gr) {
                    return true
                }
            }
            S.Repeat(_, inner) => {
                if writes_group(b, inner, gr) {
                    return true
                }
            }
            S.If(_, t, e) => {
                if writes_group(b, t, gr) || writes_group(b, e, gr) {
                    return true
                }
            }
            _ => {}
        }
    }
    false
}

// The constant a block's last top-level write of group gr writes, or
// 1 << 40 when it is not a constant at the top level.
#[comptime]
fn last_write(b: &Body, blk: Block, gr: u8) -> u64 {
    var v: u64 = 1 << 40
    for i in 0..blk.len as usize {
        let st = &b.stmts[b.kids[blk.first as usize + i] as usize]
        match st.s {
            S.Set(Place.Pins(x), e) => {
                if x == gr {
                    v = if let E.Int(c) = b.exprs[e as usize].e { c as u64 } else { 1 << 40 }
                }
            }
            S.Loop(inner) => {
                if writes_group(b, inner, gr) {
                    v = 1 << 40
                }
            }
            S.Repeat(_, inner) => {
                if writes_group(b, inner, gr) {
                    v = 1 << 40
                }
            }
            S.If(_, t, e) => {
                if writes_group(b, t, gr) || writes_group(b, e, gr) {
                    v = 1 << 40
                }
            }
            _ => {}
        }
    }
    v
}

// Padding: n cycles of code that does nothing.
#[comptime]
pub fn pad(g: &mut Gen, h: &Header, n: u32) {
    isa_pad(g, h, n)
}

// A constraint point's pad, to want(te) + lag; a join's may be a yield.
#[comptime]
fn pad_at(g: &mut Gen, h: &Header, n: u32, join: bool, back: u32) {
    if join {
        pad_to(g, h, n, exact_at(g) - back as u64 * 65536, g.te as i64 - g.lag_te as i64)
    } else {
        isa_pad(g, h, n)
    }
}

// The exact cycle (× 65536) of the constraint point at te: want(te) + lag
// without its rounding.
#[comptime]
pub fn exact_at(g: &Gen) -> u64 {
    let x = wexact(g, g.te) as i64 + g.lag as i64 * 65536
    if x < 0 { 0 } else { x as u64 }
}

#[comptime]
fn put_txt(t: &mut [u8; ..32], s: &[u8]) {
    for c in s {
        if t.len() < 32 {
            t.push(c)
        }
    }
}

// Does a block wait for the CPU somewhere: a stream's next() or push()
// (a FIFO that may be empty or full), `irq wait N` or `wait irq N`?
#[comptime]
fn stalls(b: &Body, blk: Block) -> bool {
    for i in 0..blk.len as usize {
        let st = &b.stmts[b.kids[blk.first as usize + i] as usize]
        let yes = match st.s {
            S.Let(_, e) => expr_next(b, e),
            S.Set(_, e) => expr_next(b, e),
            S.Push(_, _, _) => true,
            S.Irq(op, _) => op == IrqOp.Wait,
            S.WaitIrq(_) => true,
            S.Loop(inner) => stalls(b, inner),
            S.Repeat(_, inner) => stalls(b, inner),
            S.If(c, t, e) => expr_next(b, c) || stalls(b, t) || stalls(b, e),
            _ => false,
        }
        if yes {
            return true
        }
    }
    false
}

#[comptime]
fn expr_next(b: &Body, e: u16) -> bool {
    match b.exprs[e as usize].e {
        E.Next(_, _) => true,
        E.Unary(_, a) => expr_next(b, a),
        E.Binary(_, x, y) => expr_next(b, x) || expr_next(b, y),
        _ => false,
    }
}

// A verification anchor: the contract's paths start here (docs/program.md
// §17.3).
#[comptime]
pub fn anchor(g: &mut Gen) {
    g.vpath = []
    g.vc = g.c
    g.vte = g.te
}

// A loop's pass in the contract: from its head (or the exit of a loop inside
// it, the anchor after its head) to its jump back, taken.
#[comptime]
fn pass_entry(g: &mut Gen, sp: Span, want_c: u32) {
    if g.probe || g.ev.len() == MAX_EV {
        return
    }
    g.ev.push(Ev { at: g.img.len, rfrom: g.rfrom, cycles: g.c, te: g.te - g.vte, sp: sp, read: false,
        kind: EV_PASS, want: want_c, path: g.vpath, taken: true })
}
