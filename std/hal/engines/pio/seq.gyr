// The sequence grammar to PIO words (docs/program.md §11). Every
// statement is one instruction and costs its one cycle; `wait N` is delay
// bits on the instruction before it where they fit, `nop`s or a counted
// delay loop where they do not; a forever loop wraps (wrap_target, wrap)
// for free; a counted loop is `set` and `jmp x--`, the `1 + N × (body +
// 1)` of the cost model; an if is a conditional jump, the branch, and one
// cycle to join, `2 + branch`. Pin groups get SET, side-set, OUT and MOV
// PINS by what the body writes to them; variables, counters and constants
// that do not fit an instruction get the scratch registers X and Y.

use std.program.{Header, Body, Block, S, E, Un, Bin, Place, IrqOp, Dir, Span, Msg, msg, put, put_num, put_name, fail}

const MAXI: usize = 96    // instructions a body may lower to before its count is refused
const MAXL: usize = 128   // labels of one body
const NOLAB: u16 = 0xFFFF
const NOSIDE: u8 = 0xFF
const FREE: u8 = 0xFF     // a scratch register that holds nothing
const PRESET: u8 = 0xFE   // one that holds a constant, set at load
const COUNT: u8 = 0xFD    // one that counts a loop

struct Lw {
    w: [u16; ..MAXI],     // the instructions, their delay/side-set field 0
    d: [u8; ..MAXI],      // delay cycles
    s: [u8; ..MAXI],      // side-set value, NOSIDE for none
    to: [u16; ..MAXI],    // a jump's label (NOLAB: none)
    labs: [u16; ..MAXL],  // label addresses
    merge: bool,          // the last instruction ran once, after a simple statement: a wait may lengthen it
    dmax: u8,             // the most delay an instruction takes
    reg: [u8; 2],         // what X and Y hold: FREE, PRESET, COUNT, or the variable
    rval: [u32; 2],       // a PRESET register's constant
    live: [u8; ..8],      // variables with a register, innermost last
    vreg: [u8; 8],        // a variable's register: 0 X, 1 Y
    wrapped: bool,
    wrap_target: u8,
    wrap: u8,
    out_g: u8,
    set_g: u8,
    side_g: u8,
    in_g: u8,
    jmp_g: u8,
    side_bits: u8,
    gpio: [u16; ..4],
}

#[comptime]
fn ones(n: u8) -> u32 {
    if n >= 32 { 0xFFFF_FFFF } else { ((1 as u32) << n) - 1 }
}

// ---- pin groups and constants (docs/program.md §11.1) ---------------------------

// The pin group an if's condition tests, or NONE.
#[comptime]
fn cond_pin(b: &Body, c: u16) -> u8 {
    match b.exprs[c as usize].e {
        E.Pin(g) => g,
        E.Unary(Un.Not, a) => cond_pin(b, a),
        E.Binary(_, a, _) => cond_pin(b, a),
        _ => NONE,
    }
}

#[comptime]
fn group_msg(h: &Header, m: &mut Msg, g: u8) {
    put_name(m, &h.pins[g as usize].name)
}

#[comptime]
fn roles(h: &Header, b: &Body, l: &mut Lw) {
    var comp = NONE
    var any: u32 = 0        // groups written with a constant
    var setv: u32 = 0       // ... with one that is neither 0 nor all ones
    var first: [Span; 8] = [h.sp; 8]
    var push_g = NONE
    var wait_g = NONE
    for i in 0..b.stmts.len() {
        let st = &b.stmts[i]
        match st.s {
            S.Set(Place.Pins(g), e) => {
                if let E.Int(c) = b.exprs[e as usize].e {
                    if (any & (1 << g)) == 0 {
                        first[g as usize] = st.sp
                    }
                    any = any | 1 << g
                    if c != 0 && c != ones(h.pins[g as usize].count) {
                        setv = setv | 1 << g
                    }
                } else if comp == NONE {
                    comp = g
                } else if comp != g {
                    var m = engine_msg(h, " writes computed values to two pin groups, ")
                    group_msg(h, &mut m, comp)
                    put(&mut m, " and ")
                    group_msg(h, &mut m, g)
                    put(&mut m, ": the PIO engine writes them to one group (OUT and MOV PINS)")
                    fail(st.sp, &m)
                }
            }
            S.Push(_, e, _) => {
                if let E.Pin(g) = b.exprs[e as usize].e {
                    if push_g == NONE {
                        push_g = g
                    } else if push_g != g {
                        var m = engine_msg(h, " shifts in two pin groups, ")
                        group_msg(h, &mut m, push_g)
                        put(&mut m, " and ")
                        group_msg(h, &mut m, g)
                        put(&mut m, ": the PIO engine reads one group into its input shift register")
                        fail(st.sp, &m)
                    }
                }
            }
            S.WaitPin(g, _) => {
                if wait_g == NONE {
                    wait_g = g
                }
            }
            S.If(c, _, _) => {
                let g = cond_pin(b, c)
                if g != NONE {
                    if h.pins[g as usize].count != 1 {
                        var m = msg("an if tests one pin; ")
                        group_msg(h, &mut m, g)
                        put(&mut m, " has ")
                        put_num(&mut m, h.pins[g as usize].count as u64)
                        fail(b.exprs[c as usize].sp, &m)
                    }
                    if l.jmp_g == NONE {
                        l.jmp_g = g
                    } else if l.jmp_g != g {
                        var m = engine_msg(h, " tests two pins, ")
                        group_msg(h, &mut m, l.jmp_g)
                        put(&mut m, " and ")
                        group_msg(h, &mut m, g)
                        put(&mut m, ": the PIO engine jumps on one pin (EXECCTRL.JMP_PIN)")
                        fail(b.exprs[c as usize].sp, &m)
                    }
                }
            }
            _ => {}
        }
    }
    l.out_g = comp
    l.in_g = if push_g != NONE { push_g } else { wait_g }
    // The groups that need SET or side-set: every constant-only group, and
    // the computed group when it is given a constant other than 0 or all
    // ones (those are MOV PINS, NULL and MOV PINS, ~NULL).
    var k: [u8; ..8] = []
    for g in 0..h.pins.len() {
        if (any & (1 << g)) != 0 && (g as u8 != comp || (setv & (1 << g)) != 0) {
            if k.len() == 2 {
                var m = engine_msg(h, " writes constants to three pin groups, ")
                group_msg(h, &mut m, k[0])
                put(&mut m, ", ")
                group_msg(h, &mut m, k[1])
                put(&mut m, " and ")
                group_msg(h, &mut m, g as u8)
                put(&mut m, ": the PIO engine writes them with SET and side-set, one group each")
                fail(first[g], &m)
            }
            k.push(g as u8)
        }
    }
    if k.len() == 2 && h.pins[k[1] as usize].count > 4 && h.pins[k[0] as usize].count <= 4 {
        let t = k[0]
        k[0] = k[1]
        k[1] = t
    }
    if k.len() >= 1 {
        let g = k[0]
        if h.pins[g as usize].count > 5 {
            var m = engine_msg(h, " writes constants to ")
            group_msg(h, &mut m, g)
            put(&mut m, ", which has ")
            put_num(&mut m, h.pins[g as usize].count as u64)
            put(&mut m, " pins: the PIO engine's SET drives at most 5")
            fail(first[g as usize], &m)
        }
        l.set_g = g
    }
    if k.len() == 2 {
        let g = k[1]
        if h.pins[g as usize].count > 4 {
            var m = engine_msg(h, " writes constants to ")
            group_msg(h, &mut m, g)
            put(&mut m, " beside ")
            group_msg(h, &mut m, k[0])
            put(&mut m, ", which SET drives: side-set, the PIO engine's other way, drives at most 4 pins")
            fail(first[g as usize], &m)
        }
        l.side_g = g
        l.side_bits = h.pins[g as usize].count + 1
    }
    l.dmax = (((1 as u32) << (5 - l.side_bits)) - 1) as u8
}

// The constants an instruction cannot hold (a push of 1, a loop of 100,
// x = 40, if x == 3) go in X or Y, set once at load: Y first.
#[comptime]
fn preset(h: &Header, l: &mut Lw, c: u32, sp: Span) -> u8 {
    for r in 0..2 {
        if l.reg[r] == PRESET && l.rval[r] == c {
            return r as u8
        }
    }
    var r: usize = 1
    while r != 0xFF {
        if l.reg[r] == FREE {
            l.reg[r] = PRESET
            l.rval[r] = c
            return r as u8
        }
        if r == 0 {
            r = 0xFF
        } else {
            r -= 1
        }
    }
    var m = engine_msg(h, " needs the constants ")
    put_num(&mut m, l.rval[1] as u64)
    put(&mut m, ", ")
    put_num(&mut m, l.rval[0] as u64)
    put(&mut m, " and ")
    put_num(&mut m, c as u64)
    put(&mut m, " in scratch registers: the PIO engine has two, X and Y")
    fail(sp, &m)
}

#[comptime]
fn presets(h: &Header, b: &Body, l: &mut Lw) {
    for i in 0..b.stmts.len() {
        let st = &b.stmts[i]
        match st.s {
            S.Push(_, e, _) => {
                if let E.Int(c) = b.exprs[e as usize].e {
                    if c != 0 {
                        let _ = preset(h, l, c, st.sp)
                    }
                }
            }
            S.Let(_, e) => big_const(h, b, l, e, st.sp),
            S.Set(Place.Var(_), e) => big_const(h, b, l, e, st.sp),
            S.Repeat(n, _) => {
                if n - 1 > 31 {
                    let _ = preset(h, l, n - 1, st.sp)
                }
            }
            S.If(c, _, _) => {
                if let E.Binary(op, x, y) = b.exprs[c as usize].e {
                    if op == Bin.Eq || op == Bin.Ne {
                        if let E.Int(v) = b.exprs[y as usize].e {
                            if v != 0 && cond_pin(b, c) == NONE {
                                let _ = preset(h, l, v, st.sp)
                            }
                        }
                        if let E.Int(v) = b.exprs[x as usize].e {
                            if v != 0 && cond_pin(b, c) == NONE {
                                let _ = preset(h, l, v, st.sp)
                            }
                        }
                    }
                }
            }
            _ => {}
        }
    }
}

#[comptime]
fn big_const(h: &Header, b: &Body, l: &mut Lw, e: u16, sp: Span) {
    if let E.Int(c) = b.exprs[e as usize].e {
        if c > 31 && c != 0xFFFF_FFFF {
            let _ = preset(h, l, c, sp)
        }
    }
}

// ---- emitting --------------------------------------------------------------------

#[comptime]
fn emit(h: &Header, l: &mut Lw, w: u16, sp: Span) {
    if l.w.len() == MAXI {
        var m = engine_msg(h, " lowers to more than 96 PIO instructions; a PIO block has ")
        put_num(&mut m, SLOTS as u64)
        put(&mut m, " instruction slots")
        fail(sp, &m)
    }
    l.w.push(w)
    l.d.push(0)
    l.s.push(NOSIDE)
    l.to.push(NOLAB)
    l.merge = true
}

#[comptime]
fn last(l: &Lw) -> usize {
    l.w.len() - 1
}

#[comptime]
fn label(h: &Header, l: &mut Lw, sp: Span) -> u16 {
    if l.labs.len() == MAXL {
        fail(sp, &engine_msg(h, "'s body has more than 128 jumps for the PIO engine"))
    }
    l.labs.push(NOLAB)
    (l.labs.len() - 1) as u16
}

#[comptime]
fn place(l: &mut Lw, lab: u16) {
    l.labs[lab as usize] = l.w.len() as u16
}

#[comptime]
fn jump(h: &Header, l: &mut Lw, cond: u16, lab: u16, sp: Span) {
    emit(h, l, ins(JMP, cond, 0), sp)
    let i = last(l)
    l.to[i] = lab
}

#[comptime]
fn reg_code(r: u8) -> u16 {
    if r == 0 { X } else { Y }
}

// What a scratch register holds, for messages.
#[comptime]
fn put_reg(b: &Body, l: &Lw, m: &mut Msg, r: usize) {
    put(m, if r == 0 { "X " } else { "Y " })
    let v = l.reg[r]
    if v == PRESET {
        put(m, "the constant ")
        put_num(m, l.rval[r] as u64)
    } else if v == COUNT {
        put(m, "a loop's count")
    } else {
        put_name(m, &b.vars[v as usize].name)
    }
}

#[comptime]
fn alloc(h: &Header, b: &Body, l: &mut Lw, what: u8, sp: Span) -> u8 {
    for r in 0..2 {
        if l.reg[r] == FREE {
            l.reg[r] = what
            return r as u8
        }
    }
    var m = engine_msg(h, " needs a third scratch register here; the PIO engine has two: ")
    put_reg(b, l, &mut m, 0)
    put(&mut m, ", ")
    put_reg(b, l, &mut m, 1)
    fail(sp, &m)
}

#[comptime]
fn free_reg(h: &Header, l: &Lw) -> u8 {
    for r in 0..2 {
        if l.reg[r] == FREE {
            return r as u8
        }
    }
    NONE
}

#[comptime]
fn cannot(h: &Header, b: &Body, e: u16) -> never {
    var m = msg("the PIO engine cannot compute this in one cycle: an instruction moves a variable (x = y), ")
    put(&mut m, "inverts it (~y), takes a stream's next bits or sets 0 to 31; it has no adder and no shifter")
    fail(b.exprs[e as usize].sp, &m)
}

// ---- waits ------------------------------------------------------------------------

// n cycles after the last instruction: on its delay while it has room and
// ran once, then on nops of up to dmax + 1 cycles, or on a counted loop of
// a free scratch register when that takes fewer slots.
#[comptime]
fn wait(h: &Header, l: &mut Lw, n: u32, sp: Span) {
    var left = n
    if l.merge {
        let i = l.w.len() - 1
        let room = (l.dmax - l.d[i]) as u32
        let k = if room < left { room } else { left }
        l.d[i] = l.d[i] + k as u8
        left -= k
    }
    let per = l.dmax as u32 + 1
    while left > 0 {
        let r = free_reg(h, l)
        if (left + per - 1) / per > 2 && r != NONE {
            left = wait_loop(h, l, r, left, sp)
        } else {
            let k = if left < per { left } else { per }
            emit(h, l, NOP_WORD, sp)
            let i = last(l)
            l.d[i] = (k - 1) as u8
            left -= k
        }
    }
}

// `set r, q - 1 [d0]` and `jmp r--, self [d1]`: (1 + d0) + q × (1 + d1)
// cycles, q at most 32; the cycles left over are returned.
#[comptime]
fn wait_loop(h: &Header, l: &mut Lw, r: u8, n: u32, sp: Span) -> u32 {
    let per = l.dmax as u32 + 1
    var q: u32 = 32
    var d1 = l.dmax as u32
    var d0 = l.dmax as u32
    var m = per
    loop {
        let qq = if (n - 1) / m > 32 { 32 } else { (n - 1) / m }
        let rem = if qq >= 1 { n - qq * m } else { 0 }
        if qq >= 1 && rem >= 1 && rem <= per {
            q = qq
            d1 = m - 1
            d0 = rem - 1
            break
        }
        if m == 1 {
            break
        }
        m -= 1
    }
    let used = (1 + d0) + q * (1 + d1)
    emit(h, l, ins(SET, reg_code(r), (q - 1) as u16), sp)
    let i = last(l)
    l.d[i] = d0 as u8
    let head = l.w.len() as u16
    emit(h, l, ins(JMP, if r == 0 { 2 } else { 4 }, head), sp)
    let j = last(l)
    l.d[j] = d1 as u8
    l.merge = false
    n - used
}

// ---- statements -------------------------------------------------------------------

#[comptime]
fn mov(dst: u16, op: u16, src: u16) -> u16 {
    ins(MOV, dst, op << 3 | src)
}

// Whether to_reg takes e: a constant, a variable, ~ of either, a
// stream's next bits.
#[comptime]
fn movable(b: &Body, e: u16) -> bool {
    match b.exprs[e as usize].e {
        E.Int(_) => true,
        E.Var(_) => true,
        E.Next(_, _) => true,
        E.Unary(Un.Inv, a) => {
            match b.exprs[a as usize].e {
                E.Int(_) => true,
                E.Var(_) => true,
                _ => false,
            }
        }
        _ => false,
    }
}

// The value of expression e into scratch register r.
#[comptime]
fn to_reg(h: &Header, b: &Body, l: &mut Lw, r: u8, e: u16, sp: Span) {
    let dst = reg_code(r)
    match b.exprs[e as usize].e {
        E.Int(c) => {
            int_to(h, l, dst, c, sp)
        }
        E.Var(u) => {
            emit(h, l, mov(dst, 0, reg_code(l.vreg[u as usize])), sp)
        }
        E.Unary(Un.Inv, a) => {
            match b.exprs[a as usize].e {
                E.Var(u) => {
                    emit(h, l, mov(dst, 1, reg_code(l.vreg[u as usize])), sp)
                }
                E.Int(c) => {
                    int_to(h, l, dst, ~c, sp)
                }
                _ => cannot(h, b, e),
            }
        }
        E.Next(_, n) => {
            emit(h, l, ins(OUT, dst, (n % 32) as u16), sp)
        }
        _ => cannot(h, b, e),
    }
}

#[comptime]
fn int_to(h: &Header, l: &mut Lw, dst: u16, c: u32, sp: Span) {
    if c <= 31 {
        emit(h, l, ins(SET, dst, c as u16), sp)
    } else if c == 0xFFFF_FFFF {
        emit(h, l, mov(dst, 1, NULL), sp)
    } else {
        let p = preset(h, l, c, sp)
        emit(h, l, mov(dst, 0, reg_code(p)), sp)
    }
}

// G = e for pin group g.
#[comptime]
fn pins_write(h: &Header, b: &Body, l: &mut Lw, g: u8, e: u16, sp: Span) {
    match b.exprs[e as usize].e {
        E.Int(c) => {
            let n = h.pins[g as usize].count
            if c > ones(n) {
                var m = msg("")
                put_name(&mut m, &h.pins[g as usize].name)
                put(&mut m, " has ")
                put_num(&mut m, n as u64)
                put(&mut m, if n == 1 { " pin: " } else { " pins: " })
                put_num(&mut m, c as u64)
                put(&mut m, " does not fit it")
                fail(b.exprs[e as usize].sp, &m)
            }
            if g == l.set_g {
                emit(h, l, ins(SET, PINS, c as u16), sp)
            } else if g == l.side_g {
                emit(h, l, NOP_WORD, sp)
                let i = last(l)
                l.s[i] = c as u8
            } else if c == 0 {
                emit(h, l, mov(PINS, 0, NULL), sp)
            } else {
                emit(h, l, mov(PINS, 1, NULL), sp)
            }
        }
        E.Var(u) => {
            emit(h, l, mov(PINS, 0, reg_code(l.vreg[u as usize])), sp)
        }
        E.Unary(Un.Inv, a) => {
            if let E.Var(u) = b.exprs[a as usize].e {
                emit(h, l, mov(PINS, 1, reg_code(l.vreg[u as usize])), sp)
            } else {
                cannot(h, b, e)
            }
        }
        E.Next(_, n) => {
            emit(h, l, ins(OUT, PINS, (n % 32) as u16), sp)
        }
        _ => cannot(h, b, e),
    }
}

#[comptime]
fn in_push(h: &Header, b: &Body, l: &mut Lw, e: u16, n: u8, sp: Span) {
    let src = match b.exprs[e as usize].e {
        E.Pin(_) => PINS,
        E.Var(u) => reg_code(l.vreg[u as usize]),
        E.Int(c) => {
            if c == 0 { NULL } else { reg_code(preset(h, l, c, sp)) }
        }
        _ => cannot(h, b, e),
    }
    emit(h, l, ins(IN, src, (n % 32) as u16), sp)
}

// The jump an if's condition makes, and whether it is taken when the
// condition holds: PIN (high), !X / !Y (zero), X!=Y.
struct Cond {
    c: u16,
    then: bool,
}

#[comptime]
fn cond(h: &Header, b: &Body, l: &mut Lw, c: u16) -> Cond {
    let bad = Cond { c: 0xFF, then: false }
    let r = match b.exprs[c as usize].e {
        E.Pin(_) => Cond { c: 6, then: true },
        E.Var(v) => Cond { c: zero_cond(l, v), then: false },
        E.Unary(Un.Not, a) => {
            match b.exprs[a as usize].e {
                E.Pin(_) => Cond { c: 6, then: false },
                E.Var(v) => Cond { c: zero_cond(l, v), then: true },
                _ => bad,
            }
        }
        E.Binary(op, x, y) => {
            if op != Bin.Eq && op != Bin.Ne {
                bad
            } else {
                let eq = op == Bin.Eq
                var a = x
                var k = y
                if let E.Int(_) = b.exprs[x as usize].e {
                    a = y
                    k = x
                }
                match b.exprs[a as usize].e {
                    E.Pin(_) => {
                        if let E.Int(v) = b.exprs[k as usize].e {
                            if v <= 1 { Cond { c: 6, then: (v == 1) == eq } } else { bad }
                        } else {
                            bad
                        }
                    }
                    E.Var(v) => {
                        match b.exprs[k as usize].e {
                            E.Int(0) => Cond { c: zero_cond(l, v), then: eq },
                            E.Int(n) => {
                                let p = preset(h, l, n, b.exprs[k as usize].sp)
                                two_regs(l, l.vreg[v as usize], p, eq)
                            }
                            E.Var(u) => two_regs(l, l.vreg[v as usize], l.vreg[u as usize], eq),
                            _ => bad,
                        }
                    }
                    _ => bad,
                }
            }
        }
        _ => bad,
    }
    if r.c == 0xFF {
        var m = msg("the PIO engine cannot jump on this: an if tests a pin (if clk, if !clk, if clk == 1), ")
        put(&mut m, "a variable against 0 (if x, if x == 0) or two variables (if x == y)")
        fail(b.exprs[c as usize].sp, &m)
    }
    r
}

#[comptime]
fn zero_cond(l: &Lw, v: u8) -> u16 {
    if l.vreg[v as usize] == 0 { 1 } else { 3 }
}

#[comptime]
fn two_regs(l: &Lw, a: u8, b: u8, eq: bool) -> Cond {
    if a == b {
        return Cond { c: 0xFF, then: false }
    }
    Cond { c: 5, then: !eq }
}

#[comptime]
fn lower_block(h: &Header, b: &Body, l: &mut Lw, blk: Block, cont: u16) {
    let mark = l.live.len()
    l.merge = false
    var k: u16 = 0
    while k < blk.len {
        let s = b.kids[(blk.first + k) as usize] as usize
        lower_stmt(h, b, l, s, if k + 1 == blk.len { cont } else { NOLAB })
        k += 1
    }
    while l.live.len() > mark {
        let v = l.live.pop().unwrap()
        l.reg[l.vreg[v as usize] as usize] = FREE
    }
}

// Does block blk end with a forever loop?
#[comptime]
fn ends_forever(b: &Body, blk: Block) -> bool {
    if blk.len == 0 {
        return false
    }
    let s = b.kids[(blk.first + blk.len - 1) as usize] as usize
    if let S.Loop(_) = b.stmts[s].s {
        return true
    }
    false
}

#[comptime]
fn ends_if(b: &Body, blk: Block) -> bool {
    if blk.len == 0 {
        return false
    }
    let s = b.kids[(blk.first + blk.len - 1) as usize] as usize
    if let S.If(_, _, _) = b.stmts[s].s {
        return true
    }
    false
}

// cont: the label the statement continues at when it is a forever loop's
// last (its head), else NOLAB.
#[comptime]
fn lower_stmt(h: &Header, b: &Body, l: &mut Lw, i: usize, cont: u16) {
    let sp = b.stmts[i].sp
    match b.stmts[i].s {
        S.Let(v, e) => {
            if !movable(b, e) {
                cannot(h, b, e)
            }
            let r = alloc(h, b, l, v, sp)
            l.vreg[v as usize] = r
            l.live.push(v)
            to_reg(h, b, l, r, e, sp)
        }
        S.Set(Place.Var(v), e) => {
            let r = l.vreg[v as usize]
            var dec = false
            if let E.Binary(Bin.Sub, x, y) = b.exprs[e as usize].e {
                if let E.Var(u) = b.exprs[x as usize].e {
                    if let E.Int(1) = b.exprs[y as usize].e {
                        dec = u == v
                    }
                }
            }
            if dec {
                // x -= 1 is `jmp x--` to the next instruction
                let next = l.w.len() as u16 + 1
                emit(h, l, ins(JMP, if r == 0 { 2 } else { 4 }, next), sp)
            } else {
                to_reg(h, b, l, r, e, sp)
            }
        }
        S.Set(Place.Pins(g), e) => pins_write(h, b, l, g, e, sp),
        S.Push(_, e, n) => in_push(h, b, l, e, n, sp),
        S.Wait(n, _) => wait(h, l, n, sp),
        S.WaitPin(g, level) => {
            let pol: u16 = if level { 4 } else { 0 }
            if g == l.in_g {
                emit(h, l, ins(WAIT, pol | 1, 0), sp)
            } else {
                if l.gpio.len() == MAX_GPIO {
                    fail(sp, &engine_msg(h, " waits on more than 4 pins outside its input group"))
                }
                emit(h, l, ins(WAIT, pol, 0), sp)
                let at = last(l)
                let _ = l.gpio.push(at as u16 | (g as u16) << 8)
            }
        }
        S.WaitIrq(n) => {
            emit(h, l, ins(WAIT, 4 | 2, n as u16), sp)
        }
        S.Irq(op, n) => {
            let a: u16 = match op {
                IrqOp.Set => 0,
                IrqOp.Clear => 2,
                IrqOp.Wait => 1,
            }
            emit(h, l, ins(IRQ, a, n as u16), sp)
        }
        S.Repeat(n, blk) => {
            let r = alloc(h, b, l, COUNT, sp)
            int_to(h, l, reg_code(r), n - 1, sp)
            let head = l.w.len() as u16
            lower_block(h, b, l, blk, NOLAB)
            emit(h, l, ins(JMP, if r == 0 { 2 } else { 4 }, head), sp)
            l.merge = false
            l.reg[r as usize] = FREE
        }
        S.Loop(blk) => {
            let head = label(h, l, sp)
            place(l, head)
            if !l.wrapped && !ends_forever(b, blk) {
                l.wrapped = true
                l.wrap_target = l.w.len() as u8
                lower_block(h, b, l, blk, head)
                l.wrap = (l.w.len() - 1) as u8
            } else {
                lower_block(h, b, l, blk, head)
                if !ends_forever(b, blk) && !ends_if(b, blk) {
                    // the back edge takes a cycle: one of the last
                    // instruction's delay, which a wait put there
                    let last = l.w.len() - 1
                    if !l.merge || l.d[last] == 0 {
                        var m = engine_msg(h, " has a second forever loop; the PIO engine wraps one for free, ")
                        put(&mut m, "and this one's jump back needs a cycle of a wait at its end")
                        fail(sp, &m)
                    }
                    l.d[last] = l.d[last] - 1
                    jump(h, l, 0, head, sp)
                }
            }
            l.merge = false
        }
        S.If(c, then, other) => lower_if(h, b, l, c, then, other, cont, sp),
        S.Asm(_, _) => fail(sp, &msg("an asm block is a program's whole body")),
    }
}

// jmp COND, T; the fall-through branch; jmp END (its join cycle); T: the
// taken branch, and its join cycle on its last instruction's delay or a
// nop. In a forever loop's last place END is the loop's head; in the one
// that does not wrap the taken branch jumps there too.
#[comptime]
fn lower_if(h: &Header, b: &Body, l: &mut Lw, c: u16, then: Block, other: Block, cont: u16, sp: Span) {
    let k = cond(h, b, l, c)
    let lt = label(h, l, sp)
    let end = if cont != NOLAB { cont } else { label(h, l, sp) }
    jump(h, l, k.c, lt, sp)
    lower_block(h, b, l, if k.then { other } else { then }, NOLAB)
    jump(h, l, 0, end, sp)
    place(l, lt)
    lower_block(h, b, l, if k.then { then } else { other }, NOLAB)
    let wraps = cont != NOLAB && l.wrapped && l.labs[cont as usize] == l.wrap_target as u16 &&
        l.wrap == 0xFF
    if cont != NOLAB && !wraps {
        jump(h, l, 0, end, sp)
    } else if l.merge && l.d[l.w.len() - 1] < l.dmax {
        let last = l.w.len() - 1
        l.d[last] = l.d[last] + 1
    } else {
        emit(h, l, NOP_WORD, sp)
    }
    l.merge = false
    if cont == NOLAB {
        place(l, end)
    }
}

// The body's statements to words (docs/program.md §11).
#[comptime]
pub fn lower_seq(h: &Header, b: &Body, img: &mut Image) {
    var l = Lw {
        w: [],
        d: [],
        s: [],
        to: [],
        labs: [],
        merge: false,
        dmax: 31,
        reg: [FREE, FREE],
        rval: [0, 0],
        live: [],
        vreg: [0; 8],
        wrapped: false,
        wrap_target: 0,
        wrap: 0xFF,
        out_g: NONE,
        set_g: NONE,
        side_g: NONE,
        in_g: NONE,
        jmp_g: NONE,
        side_bits: 0,
        gpio: [],
    }
    roles(h, b, &mut l)
    presets(h, b, &mut l)
    lower_block(h, b, &mut l, b.top, NOLAB)
    if !ends_forever(b, b.top) {
        // the body ran once: the machine stays on a jump to itself
        let here = l.w.len() as u16
        emit(h, &mut l, ins(JMP, 0, here), h.sp)
    }
    let n = l.w.len()
    if n as u32 > SLOTS {
        var m = engine_msg(h, " lowers to ")
        put_num(&mut m, n as u64)
        put(&mut m, " instructions on the PIO engine: a PIO block has ")
        put_num(&mut m, SLOTS as u64)
        put(&mut m, " instruction slots, shared by its ")
        put_num(&mut m, MACHINES as u64)
        put(&mut m, " state machines")
        fail(h.sp, &m)
    }
    let dbits = 5 - l.side_bits
    for i in 0..n {
        var w = l.w[i]
        if l.to[i] != NOLAB {
            w = w | l.labs[l.to[i] as usize]
        }
        var f = l.d[i] as u16
        if l.s[i] != NOSIDE {
            f = f | 0x10 | (l.s[i] as u16) << dbits
        }
        img.words[i] = w | f << 8
    }
    img.len = n as u8
    if l.wrap != 0xFF {
        img.wrap_target = l.wrap_target
        img.wrap = l.wrap
    } else {
        img.wrap_target = 0
        img.wrap = (n - 1) as u8
    }
    img.out_group = l.out_g
    img.set_group = l.set_g
    img.side_group = l.side_g
    img.side_bits = l.side_bits
    img.side_opt = l.side_g != NONE
    img.in_group = l.in_g
    img.jmp_group = l.jmp_g
    for k in 0..l.gpio.len() {
        img.gpio[k] = l.gpio[k]
    }
    img.ngpio = l.gpio.len() as u8
    for r in 0..2 {
        if l.reg[r] == PRESET {
            img.preset = img.preset | (1 as u8) << r
            if r == 0 {
                img.x = l.rval[0]
            } else {
                img.y = l.rval[1]
            }
        }
    }
}
