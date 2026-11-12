// The cpu engine's isr mode (docs/program.md §17.11): which bodies run
// from a timer's compare interrupt, one step between two waits a call,
// and the pieces of the walk (gen.mt) that make such a step.
//
// A body runs in isr mode when every gap between two of its pin events is
// at least the family's minimum (isa_isr_min: the round trip from a step's
// end to the next step's first instruction, plus an allowance for the
// interrupts that may delay it), and each wait on a pin can be polled (a
// quarter of the time from the wait to the first pin event after it is at
// least the round trip). Otherwise it runs as a burst. [program.NAME] mode
// forces either; isr where the rule fails is an error naming the gap.
//
// In isr mode the walk is the burst's, with every pad of at least the round
// trip (ymin) turned into a yield: the routine stores the index of a step
// table entry in its state and stalls with ST_TIME; the runtime schedules
// the next compare at the region's anchor plus that entry, in ticks of the
// timer, with a fraction carried from step to step (no drift); the step
// resumes where the pad would have ended. The anchor is the time of the
// region's start, which the routine reads from the timer there (the slot
// RAW, with REGF the entry of its offset); a loop whose pass yields moves
// the anchor on by the pass at its back edge (ADV), so the walk's one pass
// stands for every pass. The table lives at the end of the Image's code
// array: code[MAX_CODE - 1] is 0x8000 | entries, entry k (from 1) the two
// halfwords at MAX_CODE - 1 - 2k, low first: a signed number of 1/256
// ticks. A slot holds an entry's index, with bit 7 set when it counts
// from the step's own compare (a poll, or REGF after a stall) instead of
// the anchor (or, REGF, the timer's count).

use std.program.{Header, Body, Block, S, E, Place, IrqOp, Dir, Span, Msg, msg, put, put_num, put_name, fail}

pub const MAX_DT: usize = 16
pub const UNSET: u32 = 0xFFFF_FFFF

// Why the routine returned, beyond cpu.mt's: a step's end, and `wait irq N`.
pub const ST_TIME: u8 = 6    // a yield: the next step at the anchor (or the compare) plus entry NEXT
pub const ST_IRQW: u8 = 7    // at `wait irq N`: until another program raises flag N

// The slots of the state an isr-mode routine writes (isa_set_slot).
pub const SL_NEXT: u8 = 0    // the entry of the next step
pub const SL_ADV: u8 = 1     // the entry the anchor moves on by: a loop pass (0: none)
pub const SL_REGF: u8 = 2    // a region began: the entry of its offset from RAW (0: none)

// An entry of the step table: core cycles × 65536, converted to ticks of
// the timer when the Image is written; poll: from the step's own compare.
pub struct Dt {
    pub cyc: i64,
    pub poll: bool,
    pub te: i64,       // the program cycles in cyc (set_clock rescales them); the rest is core cycles
}

// What the mode selection found (Gen.sel): the shortest gap between two
// pin events, where, and the poll period of the waits on a pin.
pub struct Sel {
    pub mode: u8,           // 1 burst, 2 isr
    pub forced: bool,       // [program.NAME] mode gave it
    pub gap: u32,           // core cycles (UNSET: no two pin events)
    pub gap_te: u32,        // program cycles
    pub at: Span,           // the later event of that gap
    pub min: u32,           // isa_isr_min()
    pub why: u8,            // WHY_*: what keeps the body from isr mode
    pub why_sp: Span,
    pub why_n: u32,
    pub poll: u32,          // core cycles between two looks at a pin waited for
    pub pmin_te: u32,       // program cycles from a wait on a pin to the event after it (UNSET: none)
}

pub const WHY_NONE: u8 = 0
pub const WHY_GAP: u8 = 1      // a gap under the minimum
pub const WHY_POLL: u8 = 2     // a wait on a pin too close to the event after it
pub const WHY_TIMER: u8 = 3    // the part names no timer for the cpu engine
pub const WHY_LONG: u8 = 4     // a gap longer than the timer counts

// ---- the selection ---------------------------------------------------------------

// The selection reads a walk of the body as a burst (Gen.scan: no too-slow
// errors, `wait irq` and a forever loop that never stalls let through): at
// each pin event the program cycles since the event before it in the same
// region, and across each loop's back edge; at the first event of a region
// that began at a wait on a pin, the program cycles since the wait.

#[comptime]
fn expr_pins(b: &Body, e: u16) -> bool {
    match b.exprs[e as usize].e {
        E.Pin(_) => true,
        E.Unary(_, a) => expr_pins(b, a),
        E.Binary(_, x, y) => expr_pins(b, x) || expr_pins(b, y),
        _ => false,
    }
}

// Does statement si itself (not a block in it) touch a pin: a write, a
// read in its expression, or an if's test.
#[comptime]
pub fn has_event(b: &Body, si: usize) -> bool {
    match b.stmts[si].s {
        S.Set(Place.Pins(_), _) => true,
        S.Set(Place.Var(_), e) => expr_pins(b, e),
        S.Let(_, e) => expr_pins(b, e),
        S.Push(_, e, _) => expr_pins(b, e),
        S.If(c, _, _) => expr_pins(b, c),
        _ => false,
    }
}

// A gap seen by the scan: te program cycles, ending at sp.
#[comptime]
pub fn scan_gap(g: &mut Gen, te: u32, sp: Span) {
    if g.scan && !g.probe && te < g.gmin {
        g.gmin = te
        g.gmin_sp = sp
    }
}

// The scan at a pin event (pin_event): the gap from the event before it in
// its region, or, the region's first after a wait on a pin, the time since.
#[comptime]
pub fn scan_event(g: &mut Gen, sp: Span) {
    if !g.scan || g.probe {
        return
    }
    if g.ev_set && g.ev_from == g.rfrom {
        if g.te > g.ev_te {
            scan_gap(g, g.te - g.ev_te, sp)
        }
    } else if g.pinreg && g.te < g.pmin {
        g.pmin = g.te
        g.pmin_sp = g.last
    }
    if g.fmark {
        g.fmark = false
        g.fev = g.te
        g.fev_sp = sp
    }
    g.ev_set = true
    g.ev_te = g.te
    g.ev_from = g.rfrom
}

#[comptime]
fn cycles_of(te: u32, hz: u64, clk: u64) -> u32 {
    let c = te as u64 * hz / clk
    if c > 0xFFFF_FFFE { UNSET - 1 } else { c as u32 }
}

// The mode of a body (docs/program.md §17.11): from mote.toml, else isr
// when the scan s finds every gap at least the minimum and every wait on
// a pin pollable.
#[comptime]
pub fn choose_mode(h: &Header, s: &Gen) -> Sel {
    var r = Sel { mode: 1, forced: h.mode != 0, gap: UNSET, gap_te: s.gmin, at: s.gmin_sp, min: isa_isr_min(),
        why: WHY_NONE, why_sp: h.sp, why_n: 0, poll: 0, pmin_te: s.pmin }
    if s.gmin != UNSET {
        r.gap = cycles_of(s.gmin, s.hz, s.clk)
    }
    if s.pmin != UNSET {
        // a quarter of the time to the first event, at least two round
        // trips (a poll step takes about one)
        r.poll = cycles_of(s.pmin, s.hz, s.clk) / 4
        if r.poll < 2 * isa_yield_min() {
            r.poll = 2 * isa_yield_min()
        }
    }
    if CPU_TIMER_HZ == 0 {
        r.why = WHY_TIMER
    } else if r.gap != UNSET && r.gap < r.min {
        r.why = WHY_GAP
        r.why_sp = s.gmin_sp
        r.why_n = r.gap
    } else if s.pmin != UNSET && cycles_of(s.pmin, s.hz, s.clk) < 2 * r.poll {
        r.why = WHY_POLL
        r.why_sp = s.pmin_sp
        r.why_n = cycles_of(s.pmin, s.hz, s.clk)
    } else if r.gap != UNSET && ticks_of(r.gap as i64 * 65536) >= (1 << 38) {
        r.why = WHY_LONG
        r.why_sp = s.gmin_sp
        r.why_n = r.gap
    }
    if h.mode == 2 {
        if r.why != WHY_NONE {
            fail(h.mode_sp, &why_msg(h, &r, true))
        }
        r.mode = 2
    } else if h.mode == 0 && r.why == WHY_NONE {
        r.mode = 2
    }
    r
}

#[comptime]
pub fn why_msg(h: &Header, s: &Sel, forced: bool) -> Msg {
    var m = engine_msg(h, if forced { " cannot run in isr mode on the cpu engine: " } else { " runs as a burst: " })
    if s.why == WHY_TIMER {
        put(&mut m, "the part names no timer for it (CPU_TIMER_HZ is 0 in its manifest)")
    } else if s.why == WHY_GAP {
        put(&mut m, "two of its pin events are ")
        put_num(&mut m, s.why_n as u64)
        put(&mut m, " cycles apart (")
        put_num(&mut m, s.gap_te as u64)
        put(&mut m, if s.gap_te == 1 { " program cycle" } else { " program cycles" })
        put(&mut m, ") at line ")
        put_num(&mut m, s.why_sp.line as u64)
        put(&mut m, ", where a step from the timer's interrupt needs at least ")
        put_num(&mut m, s.min as u64)
    } else if s.why == WHY_POLL {
        put(&mut m, "the wait on a pin at line ")
        put_num(&mut m, s.why_sp.line as u64)
        put(&mut m, " is followed by a pin event ")
        put_num(&mut m, s.why_n as u64)
        put(&mut m, " cycles later, too soon to poll the pin from the timer (it must be at least twice the poll, a quarter of it or two round trips ")
        put_num(&mut m, isa_yield_min() as u64)
        put(&mut m, ")")
    } else {
        put(&mut m, "a gap of ")
        put_num(&mut m, s.why_n as u64)
        put(&mut m, " cycles at line ")
        put_num(&mut m, s.why_sp.line as u64)
        put(&mut m, " is longer than the timer counts in isr mode (2^22 ticks)")
    }
    m
}

// ---- the step table ---------------------------------------------------------------

// Ticks of the timer × 65536 for core cycles × 65536 (toward zero).
#[comptime]
pub fn ticks_of(cyc: i64) -> i64 {
    let f = core_hz() as i64
    let t = CPU_TIMER_HZ as i64
    let a = if cyc < 0 { 0 - cyc } else { cyc }
    let m = (a / f) * t + (a % f) * t / f
    if cyc < 0 { 0 - m } else { m }
}

// The slot value for cyc (core cycles × 65536): its entry's index, from
// 1, with bit 7 set for one that counts from the step's own compare (poll).
#[comptime]
pub fn dt_index(g: &mut Gen, h: &Header, cyc: i64, poll: bool, te: i64) -> u8 {
    let p: u8 = if poll { 0x80 } else { 0 }
    for k in 0..g.dts.len() {
        if g.dts[k].cyc == cyc && g.dts[k].te == te {
            return (k + 1) as u8 | p
        }
    }
    if g.dts.len() == MAX_DT {
        var m = engine_msg(h, " needs more than ")
        put_num(&mut m, MAX_DT as u64)
        put(&mut m, " different steps on the cpu engine's timer (MAX_DT)")
        fail(h.sp, &m)
    }
    g.dts.push(Dt { cyc: cyc, poll: poll, te: te })
    g.dts.len() as u8 | p
}

// The table into the Image's code array, after the routine: the mark
// (0x8000 | entries, 0x4000 when set_clock's part follows), the entries,
// then, when the Image has room, what set_clock needs to rescale them
// (docs/program.md §17.11.7): each entry's program cycles (two halfwords,
// signed), and the lowest and highest program clocks in Hz (two halfwords
// each) at which every entry stays within the timer's count and every gap
// at least the isr minimum.
#[comptime]
pub fn write_table(g: &mut Gen, h: &Header) {
    let n = g.dts.len()
    if g.img.len as usize + 1 + 2 * n > MAX_CODE {
        var m = engine_msg(h, "'s routine and its ")
        put_num(&mut m, n as u64)
        put(&mut m, " steps take more than the ")
        put_num(&mut m, (MAX_CODE * 2) as u64)
        put(&mut m, " bytes an Image holds on the cpu engine (MAX_CODE)")
        fail(h.sp, &m)
    }
    let room = g.img.len as usize + 1 + 4 * n + 4 <= MAX_CODE
    g.img.code[MAX_CODE - 1] = 0x8000 | (if room { 0x4000 } else { 0 }) | n as u16
    let tick = CPU_TIMER_HZ as i64
    var fmin: i64 = 1
    for k in 0..n {
        let t = ticks_of(g.dts[k].cyc) / 256
        if t >= (1 << 30) || t <= 0 - (1 << 30) {
            fail(h.sp, &engine_msg(h, " waits longer than the cpu engine's timer counts in isr mode (2^22 ticks)"))
        }
        let u = (if t < 0 { t + (1 << 32) } else { t }) as u64
        let at = MAX_CODE - 1 - 2 * (k + 1)
        g.img.code[at] = (u & 0xFFFF) as u16
        g.img.code[at + 1] = ((u >> 16) & 0xFFFF) as u16
        // the clock below which this entry leaves the count: its program
        // cycles' ticks, |te| × tick × 256 / f, within 2^30 less the rest
        let te = g.dts[k].te
        if te != 0 && room {
            let at_te = MAX_CODE - 1 - 2 * n - 2 * (k + 1)
            let v = (if te < 0 { te + (1 << 32) } else { te }) as u64
            g.img.code[at_te] = (v & 0xFFFF) as u16
            g.img.code[at_te + 1] = ((v >> 16) & 0xFFFF) as u16
            let a = if te < 0 { 0 - te } else { te }
            let rest = t - te * tick * 256 / g.clk as i64
            let ra = if rest < 0 { 0 - rest } else { rest }
            if ra < (1 << 30) {
                let f = a * tick * 256 / ((1 << 30) - ra) + 1
                if f > fmin {
                    fmin = f
                }
            }
        }
    }
    if !room {
        return
    }
    // the highest clock: every gap at least the minimum, and a pin waited
    // for still polled at least twice before the event after it
    var fmax: u64 = 0xFFFF_FFFF
    if g.sel.gap_te != UNSET {
        let f = g.sel.gap_te as u64 * g.hz / isa_isr_min() as u64
        if f < fmax {
            fmax = f
        }
    }
    if g.sel.pmin_te != UNSET && g.sel.poll != 0 {
        let f = g.sel.pmin_te as u64 * g.hz / (2 * g.sel.poll as u64)
        if f < fmax {
            fmax = f
        }
    }
    let base = MAX_CODE - 1 - 4 * n
    let lo = fmin as u64
    g.img.code[base - 2] = (lo & 0xFFFF) as u16
    g.img.code[base - 1] = ((lo >> 16) & 0xFFFF) as u16
    g.img.code[base - 4] = (fmax & 0xFFFF) as u16
    g.img.code[base - 3] = ((fmax >> 16) & 0xFFFF) as u16
}

// ---- yields ------------------------------------------------------------------------

// Core cycles × 65536 of te program cycles, exactly.
#[comptime]
pub fn wexact(g: &Gen, te: u32) -> u64 {
    let n = te as u64 * g.hz
    (n / g.clk) * 65536 + (n % g.clk) * 65536 / g.clk
}

// A yield: the next step's entry, a stall, and the resume point, after
// whose own code (isa_after_resume) the walk goes on at core cycle c_end
// of the region, exactly at end (core cycles × 65536): where the pad would
// have ended.
#[comptime]
pub fn yield_to(g: &mut Gen, h: &Header, end: u64, c_end: u32, te: i64) {
    yield_flag(g, h, end, c_end, 0, te)
}

// flag 0x40: the region's first step (its lead), whose lateness moves the
// region's timeline on instead of being caught up.
#[comptime]
pub fn yield_flag(g: &mut Gen, h: &Header, end: u64, c_end: u32, flag: u8, te: i64) {
    isr_spill(g, h)
    let rc = isa_resume_cycles(h)
    let k = dt_index(g, h, end as i64 - rc as i64 * 65536, false, te)
    isa_set_slot(g, h, SL_NEXT, k | flag)
    let lab = label(g, h)
    isa_stall(g, h, ST_TIME, lab)
    place(g, lab)
    g.c = c_end - rc
    g.cte = te
    anchor(g)
    isa_after_resume(g, h)
    g.ny += 1
    g.nyx += 1
}

// A pad of n cycles whose end is exact (core cycles × 65536 in the
// region): a yield in isr mode when it is long enough, else padding.
#[comptime]
pub fn pad_to(g: &mut Gen, h: &Header, n: u32, exact: u64, te: i64) {
    if g.isr && n >= g.ymin {
        // the step after the yield resumes as the pad would have ended
        yield_to(g, h, exact, g.c + n, te)
    } else {
        isa_pad(g, h, n)
    }
}

// Before a yield: a group whose value is a temporary register's (a pin
// read written to a pin) is kept in its own register, which survives it.
#[comptime]
fn isr_spill(g: &mut Gen, h: &Header) {
    for k in 0..h.pins.len() {
        if g.pk[k] == PK_V && g.pvl[k].kind == VK_REG && !kept(g, g.pvl[k].reg) {
            to_d(g, h, k as u8, h.sp)
        }
    }
}

#[comptime]
fn kept(g: &Gen, r: u8) -> bool {
    for k in 0..g.persist.len() {
        if g.persist[k] == r {
            return true
        }
    }
    false
}

// A region's start in isr mode: the timer read (its time is the region's
// anchor, plus the entry REGF names: the cycles from the read to the
// region's cycle 0), then (isr_lead) a step's end, so that every pin event of the region is in a step the
// timer's interrupt began: all late by the same latency.
#[comptime]
pub fn isr_region(g: &mut Gen, h: &Header) {
    isa_timer_read(g, h)
    let k = dt_index(g, h, isa_timer_read_after() as i64 * 65536, false, 0)
    isa_set_slot(g, h, SL_REGF, k)
}

// The lead of a region: its first step comes this long after its start.
#[comptime]
pub fn isr_lead(g: &mut Gen, h: &Header, slide: bool) {
    let c0 = g.c
    yield_flag(g, h, (c0 + g.ymin) as u64 * 65536, c0 + g.ymin, if slide { 0x40 } else { 0 }, g.cte)
}

// A word loop's pull or push in isr mode (gen.mt's tails): the stall out of
// line, so that the way on is straight code of known cycles; a stall sets
// REGF to restart the anchor from the step's compare when it resumes, so
// that the walk's cycle at the way back is that compare's time plus the
// cycles from here.
#[comptime]
pub fn isr_tail(g: &mut Gen, h: &Header, b: &Body, t: Tail) {
    let stall = label(g, h)
    place(g, t.lab)
    let c0 = g.c
    if t.out {
        isa_push_word_ool(g, h, t.s, t.lab, stall)
    } else {
        isa_pull_ool(g, h, t.s, t.lab, stall)
    }
    isa_reload(g, h, t)
    let tc = g.c - c0 + isa_jump_cycles()
    isa_jump(g, h, t.back)
    place(g, stall)
    let k = dt_index(g, h, (tc as i64 - t.c as i64) * 65536, true, 0 - t.cte)
    isa_set_slot(g, h, SL_REGF, k)
    isa_stall(g, h, if t.out { ST_OUT } else { ST_IN }, t.lab)
}

// Whether statement si may have a constraint point (an event, an if's
// test, a loop's events): a region's lead goes before it.
#[comptime]
pub fn needs_lead(b: &Body, si: usize) -> bool {
    if has_event(b, si) {
        return true
    }
    match b.stmts[si].s {
        S.If(_, _, _) => true,
        S.Loop(_) => true,
        S.Repeat(_, _) => true,
        _ => false,
    }
}
