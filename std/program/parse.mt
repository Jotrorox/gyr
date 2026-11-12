// std.program: the sequence-Mote parser (docs/program.md §7–§9).
//
// parse(header, tokens) turns a program body into a Body: statements and
// expressions in flat arrays, linked by index, each statement with its
// span and its cycle cost. Every statement costs one cycle, `wait N`
// costs N, a counted loop 1 + N × (body + 1), an if 2 + the branch taken
// (doc.pdf, "Programmable state machines"; the second cycle joins the
// branches, as a loop's back edge costs one: docs/program.md §8); a
// forever loop counts one iteration. A `balanced` program refuses an if
// whose branches differ in cycles, naming both counts. Errors point at
// the body's own tokens (error_at). The engines (hal/engines/*.mt) lower a Body.

pub const MAX_STMTS: usize = 256   // statements of one body
pub const MAX_EXPRS: usize = 256   // expressions of one body
pub const MAX_VARS: usize = 8      // `let` variables of one body
pub const MAX_NEST: u32 = 16       // blocks and parentheses open at once
pub const UNBOUNDED: u32 = 0xFFFF_FFFF   // a cost with no upper bound

// The statements kids[first .. first + len].
pub struct Block {
    pub first: u16,
    pub len: u16,
}

pub enum Un { Not, Inv, Neg }

pub enum Bin { Add, Sub, And, Or, Xor, Shl, Shr, Eq, Ne }

pub enum E {
    Int(u32),              // a literal
    Var(u8),               // a `let` variable: vars[k]
    Pin(u8),               // reads pin group pins[k] of the header
    Next(u8, u8),          // stream k's next bits: tx.next(n)
    Unary(Un, u16),
    Binary(Bin, u16, u16),
}

pub struct Expr {
    pub e: E,
    pub sp: Span,
}

// What an assignment writes.
pub enum Place { Var(u8), Pins(u8) }

pub enum IrqOp { Set, Clear, Wait }

pub enum S {
    Let(u8, u16),            // variable, value
    Set(Place, u16),         // data = b
    Push(u8, u16, u8),       // rx.push(v, n): out stream, value, bits
    Wait(u32, u64),          // cycles, and the duration it was written as (ns; 0: in cycles)
    WaitPin(u8, bool),       // wait until pin group k (one pin) reads the level
    WaitIrq(u8),             // wait irq n
    Irq(IrqOp, u8),          // irq set n, irq clear n, irq wait n
    Loop(Block),             // loop { } forever
    Repeat(u32, Block),      // loop N { }
    If(u16, Block, Block),   // condition, then, else (len 0: none)
    Asm(u16, u16),           // asm { }: the tokens [first, first + len) between its braces
}

pub struct Stmt {
    pub s: S,
    pub sp: Span,
    pub cycles: u32,   // fewest cycles it takes (a forever loop: one iteration)
    pub max: u32,      // most; UNBOUNDED for a wait on a pin or an irq
}

pub struct Var {
    pub name: [u8; ..32],
    pub sp: Span,
    pub bits: u8,      // the width of its value: tx.next(1) is 1 bit
}

pub struct Body {
    pub stmts: [Stmt; ..MAX_STMTS],
    pub exprs: [Expr; ..MAX_EXPRS],
    pub kids: [u16; ..MAX_STMTS],
    pub vars: [Var; ..MAX_VARS],
    pub top: Block,    // the body's own statements
    pub cycles: u32,   // the top block once through
    pub max: u32,
}

pub struct Cost {
    pub min: u32,
    pub max: u32,
}

// ---- costs -----------------------------------------------------------------

#[comptime]
pub fn plus(a: u32, b: u32) -> u32 {
    if a == UNBOUNDED || b == UNBOUNDED || a > UNBOUNDED - b {
        UNBOUNDED
    } else {
        a + b
    }
}

#[comptime]
pub fn times(a: u32, n: u32) -> u32 {
    if a == UNBOUNDED || (n != 0 && a > UNBOUNDED / n) {
        UNBOUNDED
    } else {
        a * n
    }
}

// The statements of blk once through.
#[comptime]
pub fn block_cost(b: &Body, blk: Block) -> Cost {
    var c = Cost { min: 0, max: 0 }
    var k: u16 = 0
    while k < blk.len {
        let s = b.kids[(blk.first + k) as usize] as usize
        c.min = plus(c.min, b.stmts[s].cycles)
        c.max = plus(c.max, b.stmts[s].max)
        k += 1
    }
    c
}

// ---- the parser ------------------------------------------------------------

struct P {
    pos: usize,
    b: Body,
    live: [u8; ..MAX_VARS],   // the variables in scope, innermost last
    nest: u32,
}

// What a name in a body is.
enum Name { Nothing, Var(u8), Pins(u8), Stream(u8) }

// The sequence AST of a program body (docs/program.md §7). toks ends with
// an End token at the closing brace.
#[comptime]
pub fn parse(h: &Header, toks: &[Token]) -> Body {
    var p = P {
        pos: 0,
        b: Body {
            stmts: [],
            exprs: [],
            kids: [],
            vars: [],
            top: Block { first: 0, len: 0 },
            cycles: 0,
            max: 0,
        },
        live: [],
        nest: 0,
    }
    seps(&mut p, toks)
    if is_keyword(&toks[p.pos], "asm") {
        let s = asm_body(&mut p, toks)
        p.b.kids.push(s)
        p.b.top = Block { first: 0, len: 1 }
    } else {
        p.b.top = block(&mut p, h, toks, true)
    }
    let c = block_cost(&p.b, p.b.top)
    p.b.cycles = c.min
    p.b.max = c.max
    p.b
}

// Newlines and `;` between statements.
#[comptime]
fn seps(p: &mut P, t: &[Token]) {
    while t[p.pos].kind == Kind.Newline || is_punct(&t[p.pos], ";") {
        p.pos += 1
    }
}

#[comptime]
fn expect(p: &mut P, t: &[Token], what: &[u8]) {
    if !is_punct(&t[p.pos], what) {
        var m = msg("expected ")
        put_name(&mut m, what)
        put(&mut m, ", found ")
        put_token(&mut m, &t[p.pos])
        fail(t[p.pos].sp, &m)
    }
    p.pos += 1
}

#[comptime]
fn join(a: Span, b: Span) -> Span {
    Span { file: a.file, start: a.start, end: b.end, line: a.line, col: a.col }
}

#[comptime]
fn add_stmt(p: &mut P, s: S, sp: Span, c: Cost) -> u16 {
    if p.b.stmts.len() == MAX_STMTS {
        fail(sp, &msg("this program body has more than MAX_STMTS = 256 statements"))
    }
    p.b.stmts.push(Stmt { s: s, sp: sp, cycles: c.min, max: c.max })
    (p.b.stmts.len() - 1) as u16
}

#[comptime]
fn add_expr(p: &mut P, e: E, sp: Span) -> u16 {
    if p.b.exprs.len() == MAX_EXPRS {
        fail(sp, &msg("this program body has more than MAX_EXPRS = 256 expressions"))
    }
    p.b.exprs.push(Expr { e: e, sp: sp })
    (p.b.exprs.len() - 1) as u16
}

#[comptime]
fn deeper(p: &mut P, sp: Span) {
    p.nest += 1
    if p.nest > MAX_NEST {
        fail(sp, &msg("blocks and parentheses nest deeper than MAX_NEST = 16 in this program body"))
    }
}

// Statements up to the closing brace (the body's End when top), which is
// consumed; the variables declared here go out of scope.
#[comptime]
fn block(p: &mut P, h: &Header, t: &[Token], top: bool) -> Block {
    var mine: [u16; ..MAX_STMTS] = []
    let scope = p.live.len()
    var forever = false
    if !top {
        deeper(p, t[p.pos].sp)
        expect(p, t, "{")
    }
    loop {
        seps(p, t)
        let k = t[p.pos].kind
        if k == Kind.End && top {
            break
        }
        if is_punct(&t[p.pos], "}") && !top {
            p.pos += 1
            break
        }
        if forever {
            fail(t[p.pos].sp, &msg("nothing after a loop without a count runs: it never ends"))
        }
        let s = stmt(p, h, t)
        mine.push(s)
        if let S.Loop(_) = p.b.stmts[s as usize].s {
            forever = true
        }
        let e = &t[p.pos]
        if e.kind != Kind.Newline && e.kind != Kind.End && !is_punct(e, ";") && !is_punct(e, "}") {
            var m = msg("expected the end of the statement, found ")
            put_token(&mut m, e)
            fail(e.sp, &m)
        }
    }
    while p.live.len() > scope {
        p.live.pop()
    }
    if !top {
        p.nest -= 1
    }
    let first = p.b.kids.len()
    for s in mine {
        p.b.kids.push(s)
    }
    Block { first: first as u16, len: mine.len() as u16 }
}

#[comptime]
fn stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let i = p.pos
    if is_keyword(&t[i], "let") {
        return let_stmt(p, h, t)
    }
    if is_keyword(&t[i], "loop") {
        return loop_stmt(p, h, t)
    }
    if is_keyword(&t[i], "if") {
        return if_stmt(p, h, t)
    }
    if is_keyword(&t[i], "asm") {
        fail(t[i].sp, &msg("an asm block is a program's whole body: program NAME { asm { ... } }"))
    }
    if is_word(&t[i], "wait") {
        return wait_stmt(p, h, t)
    }
    if is_word(&t[i], "irq") {
        return irq_stmt(p, t)
    }
    if t[i].kind == Kind.Ident && is_punct(&t[i + 1], ".") {
        return push_stmt(p, h, t)
    }
    if t[i].kind == Kind.Ident && assign_op(&t[i + 1]) {
        return set_stmt(p, h, t)
    }
    var m = msg("")
    if t[i].kind == Kind.Ident {
        put(&mut m, "unknown statement ")
        put_name(&mut m, &t[i].text)
    } else {
        put(&mut m, "expected a statement, found ")
        put_token(&mut m, &t[i])
    }
    put(&mut m, ": a program body has let, loop, if, wait, irq, assignments and pushes")
    fail(t[i].sp, &m)
}

// ---- names -----------------------------------------------------------------

#[comptime]
fn find(p: &P, h: &Header, name: &[u8]) -> Name {
    var k = p.live.len()
    while k > 0 {
        k -= 1
        let v = p.live[k]
        if same(&p.b.vars[v as usize].name, name) {
            return Name.Var(v)
        }
    }
    for g in 0..h.pins.len() {
        if same(&h.pins[g].name, name) {
            return Name.Pins(g as u8)
        }
    }
    for s in 0..h.streams.len() {
        if same(&h.streams[s].name, name) {
            return Name.Stream(s as u8)
        }
    }
    Name.Nothing
}

#[comptime]
fn unknown(h: &Header, t: &Token) -> never {
    var m = msg("unknown name ")
    put_name(&mut m, &t.text)
    put(&mut m, ": not a pin group, a stream or a variable of program ")
    put_name(&mut m, &h.name)
    fail(t.sp, &m)
}

// The width of an expression's value, for `let` and push.
#[comptime]
fn width(p: &P, h: &Header, e: u16) -> u8 {
    match p.b.exprs[e as usize].e {
        E.Var(v) => p.b.vars[v as usize].bits,
        E.Pin(g) => h.pins[g as usize].count,
        E.Next(_, n) => n,
        _ => 32,
    }
}

// ---- statements ------------------------------------------------------------

#[comptime]
fn one() -> Cost {
    Cost { min: 1, max: 1 }
}

// let NAME = value
#[comptime]
fn let_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    let n = p.pos
    if t[n].kind != Kind.Ident {
        var m = msg("expected a name after 'let', found ")
        put_token(&mut m, &t[n])
        fail(t[n].sp, &m)
    }
    match find(p, h, &t[n].text) {
        Name.Nothing => {}
        Name.Var(_) => {
            var m = msg("")
            put_name(&mut m, &t[n].text)
            put(&mut m, " is a variable already; assign it with '=' instead")
            fail(t[n].sp, &m)
        }
        _ => {
            var m = msg("")
            put_name(&mut m, &t[n].text)
            put(&mut m, " names a pin group or stream of program ")
            put_name(&mut m, &h.name)
            fail(t[n].sp, &m)
        }
    }
    if p.b.vars.len() == MAX_VARS {
        fail(t[n].sp, &msg("this program body has more than MAX_VARS = 8 variables"))
    }
    p.pos += 1
    expect(p, t, "=")
    let e = expr(p, h, t)
    p.b.vars.push(Var { name: t[n].text, sp: t[n].sp, bits: width(p, h, e) })
    let v = (p.b.vars.len() - 1) as u8
    p.live.push(v)
    add_stmt(p, S.Let(v, e), join(at, p.b.exprs[e as usize].sp), one())
}

#[comptime]
fn assign_op(t: &Token) -> bool {
    t.kind == Kind.Punct && (same(&t.text, "=") || same(&t.text, "+=") || same(&t.text, "-=") ||
        same(&t.text, "&=") || same(&t.text, "|=") || same(&t.text, "^=") ||
        same(&t.text, "<<=") || same(&t.text, ">>="))
}

// NAME = value, NAME op= value
#[comptime]
fn set_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let n = p.pos
    let place = match find(p, h, &t[n].text) {
        Name.Var(v) => Place.Var(v),
        Name.Pins(g) => {
            if h.pins[g as usize].dir == Dir.In {
                var m = msg("")
                put_name(&mut m, &t[n].text)
                put(&mut m, " is an 'in' pin group: the program reads it and cannot drive it")
                fail(t[n].sp, &m)
            }
            Place.Pins(g)
        }
        Name.Stream(_) => {
            var m = msg("")
            put_name(&mut m, &t[n].text)
            put(&mut m, " is a stream: the program reads one with next() and writes one with push()")
            fail(t[n].sp, &m)
        }
        Name.Nothing => unknown(h, &t[n]),
    }
    let op = t[n + 1].text
    p.pos += 2
    var e = expr(p, h, t)
    if !same(&op, "=") {
        // x op= v is x = x op v
        let cur = match place {
            Place.Var(v) => add_expr(p, E.Var(v), t[n].sp),
            Place.Pins(g) => read_pins(p, h, g, &t[n]),
        }
        let b = if same(&op, "+=") {
            Bin.Add
        } else if same(&op, "-=") {
            Bin.Sub
        } else if same(&op, "&=") {
            Bin.And
        } else if same(&op, "|=") {
            Bin.Or
        } else if same(&op, "^=") {
            Bin.Xor
        } else if same(&op, "<<=") {
            Bin.Shl
        } else {
            Bin.Shr
        }
        e = add_expr(p, E.Binary(b, cur, e), join(t[n].sp, p.b.exprs[e as usize].sp))
    }
    add_stmt(p, S.Set(place, e), join(t[n].sp, p.b.exprs[e as usize].sp), one())
}

// NAME.push(value) and NAME.push(value, bits)
#[comptime]
fn push_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let n = p.pos
    let s = match find(p, h, &t[n].text) {
        Name.Stream(s) => s,
        Name.Nothing => unknown(h, &t[n]),
        _ => {
            var m = msg("")
            put_name(&mut m, &t[n].text)
            put(&mut m, " is not a stream; only a stream has methods (next, push)")
            fail(t[n].sp, &m)
        }
    }
    let st = h.streams[s as usize]
    if !is_word(&t[n + 2], "push") {
        var m = msg("")
        if st.dir == Dir.In && is_word(&t[n + 2], "next") {
            put(&mut m, "the value of ")
            put_name(&mut m, &st.name)
            put(&mut m, ".next() goes somewhere: write 'let b = ")
            put(&mut m, &st.name)
            put(&mut m, ".next()'")
        } else {
            put(&mut m, "expected 'push' after ")
            put_name(&mut m, &st.name)
            put(&mut m, ".")
        }
        fail(t[n + 2].sp, &m)
    }
    if st.dir == Dir.In {
        var m = msg("")
        put_name(&mut m, &st.name)
        put(&mut m, " is an 'in' stream, from the CPU: the program reads it with ")
        put(&mut m, &st.name)
        put(&mut m, ".next()")
        fail(t[n + 2].sp, &m)
    }
    p.pos += 3
    expect(p, t, "(")
    let e = expr(p, h, t)
    var bits = width(p, h, e)
    if bits > st.width {
        bits = st.width
    }
    if is_punct(&t[p.pos], ",") {
        p.pos += 1
        bits = bit_count(p, t, st.width)
    }
    let end = t[p.pos].sp
    expect(p, t, ")")
    add_stmt(p, S.Push(s, e, bits), join(t[n].sp, end), one())
}

// A literal number of bits, 1 to most.
#[comptime]
fn bit_count(p: &mut P, t: &[Token], most: u8) -> u8 {
    let k = &t[p.pos]
    if k.kind != Kind.Int || k.value < 1 || k.value > most as u64 {
        var m = msg("expected a number of bits from 1 to ")
        put_num(&mut m, most as u64)
        put(&mut m, ", found ")
        put_token(&mut m, k)
        fail(k.sp, &m)
    }
    p.pos += 1
    k.value as u8
}

// loop { } and loop N { }
#[comptime]
fn loop_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    var count: u32 = 0
    if t[p.pos].kind == Kind.Int {
        let k = &t[p.pos]
        if k.value < 1 || k.value > 0x7FFF_FFFF {
            fail(k.sp, &msg("a counted loop runs 1 to 2147483647 times"))
        }
        count = k.value as u32
        p.pos += 1
    } else if !is_punct(&t[p.pos], "{") {
        var m = msg("expected a count or '{' after 'loop', found ")
        put_token(&mut m, &t[p.pos])
        fail(t[p.pos].sp, &m)
    }
    let body = block(p, h, t, false)
    let c = block_cost(&p.b, body)
    if body.len == 0 {
        fail(at, &msg("this loop has an empty body: every iteration must take a cycle"))
    }
    if count == 0 {
        return add_stmt(p, S.Loop(body), at, c)
    }
    let total = Cost { min: plus(1, times(plus(c.min, 1), count)), max: plus(1, times(plus(c.max, 1), count)) }
    add_stmt(p, S.Repeat(count, body), at, total)
}

// if cond { } [else { } | else if ...]
#[comptime]
fn if_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    let cond = expr(p, h, t)
    let then = block(p, h, t, false)
    var other = Block { first: 0, len: 0 }
    if is_keyword(&t[p.pos], "else") {
        p.pos += 1
        if is_keyword(&t[p.pos], "if") {
            deeper(p, t[p.pos].sp)
            let s = if_stmt(p, h, t)
            p.nest -= 1
            p.b.kids.push(s)
            other = Block { first: (p.b.kids.len() - 1) as u16, len: 1 }
        } else {
            other = block(p, h, t, false)
        }
    }
    let a = block_cost(&p.b, then)
    let b = block_cost(&p.b, other)
    if h.balanced && (a.min != a.max || b.min != b.max || a.min != b.min) {
        var m = msg("unbalanced branches in balanced program ")
        put_name(&mut m, &h.name)
        put(&mut m, ": the 'if' branch takes ")
        put_cost(&mut m, a)
        if other.len == 0 {
            put(&mut m, ", and there is no 'else' branch (0 cycles)")
        } else {
            put(&mut m, ", the 'else' branch ")
            put_cost(&mut m, b)
        }
        fail(at, &m)
    }
    let lo = if a.min < b.min { a.min } else { b.min }
    let hi = if a.max > b.max { a.max } else { b.max }
    add_stmt(p, S.If(cond, then, other), at, Cost { min: plus(2, lo), max: plus(2, hi) })
}

// "3 cycles", "1 cycle", "2 to 5 cycles", "2 or more cycles"
#[comptime]
pub fn put_cost(m: &mut Msg, c: Cost) {
    put_num(m, c.min as u64)
    if c.max == UNBOUNDED {
        put(m, " or more cycles")
        return
    }
    if c.max != c.min {
        put(m, " to ")
        put_num(m, c.max as u64)
    }
    put(m, if c.max == 1 { " cycle" } else { " cycles" })
}

// wait N, wait 375.ns(), wait 3.cycles(), wait irq N, wait PIN == level
#[comptime]
fn wait_stmt(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    let k = t[p.pos]
    if k.kind == Kind.Int {
        if k.value < 1 || k.value > 0xFFFF_FFFE {
            fail(k.sp, &msg("a wait takes 1 to 4294967294 cycles"))
        }
        p.pos += 1
        return add_stmt(p, S.Wait(k.value as u32, 0), join(at, k.sp), Cost { min: k.value as u32, max: k.value as u32 })
    }
    if k.kind == Kind.Qty {
        let n = wait_cycles(h, &k)
        p.pos += 1
        let ns = if k.unit == Unit.Duration { k.value } else { 0 }
        return add_stmt(p, S.Wait(n, ns), join(at, k.sp), Cost { min: n, max: n })
    }
    if is_word(&k, "irq") {
        p.pos += 1
        let n = irq_number(p, t)
        return add_stmt(p, S.WaitIrq(n), join(at, t[p.pos - 1].sp), Cost { min: 1, max: UNBOUNDED })
    }
    let e = expr(p, h, t)
    let sp = p.b.exprs[e as usize].sp
    var g: u8 = 0
    var level = true
    var ok = false
    match p.b.exprs[e as usize].e {
        E.Pin(x) => {
            g = x
            ok = true
        }
        E.Unary(Un.Not, a) => {
            if let E.Pin(x) = p.b.exprs[a as usize].e {
                g = x
                level = false
                ok = true
            }
        }
        E.Binary(op, a, b) => {
            if let E.Pin(x) = p.b.exprs[a as usize].e {
                if let E.Int(v) = p.b.exprs[b as usize].e {
                    if (op == Bin.Eq || op == Bin.Ne) && v <= 1 {
                        g = x
                        level = (v == 1) == (op == Bin.Eq)
                        ok = true
                    }
                }
            }
        }
        _ => {}
    }
    if !ok {
        fail(sp, &msg("a wait takes cycles (wait 3), a duration (wait 375.ns()), a pin level (wait clk == 1) or 'irq N'"))
    }
    if h.pins[g as usize].count != 1 {
        var m = msg("a wait on a pin level needs a group of one pin; ")
        put_name(&mut m, &h.pins[g as usize].name)
        put(&mut m, " has ")
        put_num(&mut m, h.pins[g as usize].count as u64)
        fail(sp, &m)
    }
    add_stmt(p, S.WaitPin(g, level), join(at, sp), Cost { min: 1, max: UNBOUNDED })
}

// The cycles a Qty token stands for, at the header's clock.
#[comptime]
fn wait_cycles(h: &Header, k: &Token) -> u32 {
    if k.unit == Unit.Cycles {
        if k.value < 1 || k.value > 0xFFFF_FFFE {
            fail(k.sp, &msg("a wait takes 1 to 4294967294 cycles"))
        }
        return k.value as u32
    }
    if k.unit != Unit.Duration {
        var m = msg("a wait takes cycles or a duration, not ")
        put(&mut m, if k.unit == Unit.Frequency { "a frequency" } else { "a voltage" })
        put(&mut m, ": ")
        put_name(&mut m, &k.text)
        fail(k.sp, &m)
    }
    if h.clock == 0 {
        var m = msg("wait ")
        put(&mut m, &k.text)
        put(&mut m, " needs the program's clock: add a line 'clock 8.mhz()' to program ")
        put_name(&mut m, &h.name)
        fail(k.sp, &m)
    }
    if k.value > 1_000_000_000_000 {
        fail(k.sp, &msg("a wait is at most 1000 seconds"))
    }
    let hz = h.clock as u64
    let whole = (k.value / 1_000_000_000) * hz
    let part = (k.value % 1_000_000_000) * hz
    let cycles = whole + part / 1_000_000_000
    let rest = part % 1_000_000_000
    if rest != 0 || cycles == 0 {
        var m = msg("")
        put_num(&mut m, k.value)
        put(&mut m, " ns is not a whole number of cycles at the program's clock of ")
        put_num(&mut m, hz)
        put(&mut m, " Hz (")
        put_num(&mut m, cycles)
        put(&mut m, ".")
        put_num(&mut m, rest / 100_000_000)
        put_num(&mut m, rest / 10_000_000 % 10)
        put(&mut m, " cycles)")
        fail(k.sp, &m)
    }
    if cycles > 0xFFFF_FFFE {
        fail(k.sp, &msg("a wait takes 1 to 4294967294 cycles"))
    }
    cycles as u32
}

#[comptime]
fn irq_number(p: &mut P, t: &[Token]) -> u8 {
    let k = &t[p.pos]
    if k.kind != Kind.Int || k.value > 7 {
        var m = msg("expected an irq number from 0 to 7, found ")
        put_token(&mut m, k)
        fail(k.sp, &m)
    }
    p.pos += 1
    k.value as u8
}

// irq N, irq set N, irq clear N, irq wait N
#[comptime]
fn irq_stmt(p: &mut P, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    var op = IrqOp.Set
    if is_word(&t[p.pos], "set") {
        p.pos += 1
    } else if is_word(&t[p.pos], "clear") {
        op = IrqOp.Clear
        p.pos += 1
    } else if is_word(&t[p.pos], "wait") {
        op = IrqOp.Wait
        p.pos += 1
    }
    let n = irq_number(p, t)
    let c = if op == IrqOp.Wait { Cost { min: 1, max: UNBOUNDED } } else { one() }
    add_stmt(p, S.Irq(op, n), join(at, t[p.pos - 1].sp), c)
}

// asm { raw tokens }: the escape hatch, kept as a token range for the
// engine's own assembler (docs/program.md §9).
#[comptime]
fn asm_body(p: &mut P, t: &[Token]) -> u16 {
    let at = t[p.pos].sp
    p.pos += 1
    expect(p, t, "{")
    let first = p.pos
    var depth: u32 = 0
    loop {
        let k = &t[p.pos]
        if k.kind == Kind.End {
            fail(k.sp, &msg("expected '}' to close the asm block"))
        }
        if is_punct(k, "{") {
            depth += 1
        } else if is_punct(k, "}") {
            if depth == 0 {
                break
            }
            depth -= 1
        }
        p.pos += 1
    }
    let len = p.pos - first
    let end = t[p.pos].sp
    p.pos += 1
    seps(p, t)
    if t[p.pos].kind != Kind.End {
        fail(t[p.pos].sp, &msg("an asm block is a program's whole body: nothing may follow it"))
    }
    add_stmt(p, S.Asm(first as u16, len as u16), join(at, end), Cost { min: 0, max: UNBOUNDED })
}

// ---- expressions -----------------------------------------------------------
//
// Lowest to highest: == !=, then | ^ &, then << >>, then + -, then the
// unary ! ~ -, then a literal, a name, NAME.next(n) or ( ).

#[comptime]
fn expr(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    level(p, h, t, 0)
}

#[comptime]
fn bin_op(t: &Token, lvl: u8) -> Option<Bin> {
    if t.kind != Kind.Punct {
        return None
    }
    let s = &t.text
    if lvl == 0 {
        if same(s, "==") { return Some(Bin.Eq) }
        if same(s, "!=") { return Some(Bin.Ne) }
    } else if lvl == 1 {
        if same(s, "|") { return Some(Bin.Or) }
        if same(s, "^") { return Some(Bin.Xor) }
        if same(s, "&") { return Some(Bin.And) }
    } else if lvl == 2 {
        if same(s, "<<") { return Some(Bin.Shl) }
        if same(s, ">>") { return Some(Bin.Shr) }
    } else if lvl == 3 {
        if same(s, "+") { return Some(Bin.Add) }
        if same(s, "-") { return Some(Bin.Sub) }
    }
    None
}

#[comptime]
fn level(p: &mut P, h: &Header, t: &[Token], lvl: u8) -> u16 {
    if lvl == 4 {
        return unary(p, h, t)
    }
    var l = level(p, h, t, lvl + 1)
    loop {
        let op = bin_op(&t[p.pos], lvl)
        if op.is_none() {
            break
        }
        p.pos += 1
        let r = level(p, h, t, lvl + 1)
        let sp = join(p.b.exprs[l as usize].sp, p.b.exprs[r as usize].sp)
        l = add_expr(p, E.Binary(op.unwrap(), l, r), sp)
        if lvl == 0 {
            break   // a == b == c is not a condition
        }
    }
    l
}

#[comptime]
fn unary(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let k = &t[p.pos]
    let op = if is_punct(k, "!") {
        Some(Un.Not)
    } else if is_punct(k, "~") {
        Some(Un.Inv)
    } else if is_punct(k, "-") {
        Some(Un.Neg)
    } else {
        None
    }
    match op {
        None => primary(p, h, t),
        Some(u) => {
            let at = k.sp
            deeper(p, at)
            p.pos += 1
            let a = unary(p, h, t)
            p.nest -= 1
            add_expr(p, E.Unary(u, a), join(at, p.b.exprs[a as usize].sp))
        }
    }
}

#[comptime]
fn read_pins(p: &mut P, h: &Header, g: u8, k: &Token) -> u16 {
    if h.pins[g as usize].dir == Dir.Out {
        var m = msg("")
        put_name(&mut m, &k.text)
        put(&mut m, " is an 'out' pin group: the program drives it; make it 'inout' to read it")
        fail(k.sp, &m)
    }
    add_expr(p, E.Pin(g), k.sp)
}

#[comptime]
fn primary(p: &mut P, h: &Header, t: &[Token]) -> u16 {
    let i = p.pos
    let k = &t[i]
    if k.kind == Kind.Int {
        if k.value > 0xFFFF_FFFF {
            fail(k.sp, &msg("a value in a program body has 32 bits"))
        }
        p.pos += 1
        return add_expr(p, E.Int(k.value as u32), k.sp)
    }
    if is_keyword(k, "true") || is_keyword(k, "false") {
        p.pos += 1
        return add_expr(p, E.Int(if is_keyword(k, "true") { 1 } else { 0 }), k.sp)
    }
    if is_punct(k, "(") {
        deeper(p, k.sp)
        p.pos += 1
        let e = expr(p, h, t)
        expect(p, t, ")")
        p.nest -= 1
        return e
    }
    if k.kind == Kind.Qty {
        var m = msg("a quantity such as ")
        put(&mut m, &k.text)
        put(&mut m, " is a wait's length, not a value")
        fail(k.sp, &m)
    }
    if k.kind != Kind.Ident {
        var m = msg("expected a value, found ")
        put_token(&mut m, k)
        fail(k.sp, &m)
    }
    match find(p, h, &k.text) {
        Name.Var(v) => {
            p.pos += 1
            add_expr(p, E.Var(v), k.sp)
        }
        Name.Pins(g) => {
            p.pos += 1
            read_pins(p, h, g, k)
        }
        Name.Stream(s) => next_expr(p, h, t, s),
        Name.Nothing => unknown(h, k),
    }
}

// tx.next() and tx.next(n): the next n bits (default 1) of an in stream.
#[comptime]
fn next_expr(p: &mut P, h: &Header, t: &[Token], s: u8) -> u16 {
    let n = p.pos
    let st = h.streams[s as usize]
    if !is_punct(&t[n + 1], ".") || !is_word(&t[n + 2], "next") {
        var m = msg("")
        put_name(&mut m, &st.name)
        put(&mut m, " is a stream: read its next bits with ")
        put(&mut m, &st.name)
        put(&mut m, ".next()")
        fail(t[n].sp, &m)
    }
    if st.dir != Dir.In {
        var m = msg("")
        put_name(&mut m, &st.name)
        put(&mut m, " is an 'out' stream, to the CPU: the program writes it with ")
        put(&mut m, &st.name)
        put(&mut m, ".push(v)")
        fail(t[n + 2].sp, &m)
    }
    p.pos += 3
    expect(p, t, "(")
    var bits: u8 = 1
    if !is_punct(&t[p.pos], ")") {
        bits = bit_count(p, t, st.width)
    }
    let end = t[p.pos].sp
    expect(p, t, ")")
    add_expr(p, E.Next(s, bits), join(t[n].sp, end))
}
