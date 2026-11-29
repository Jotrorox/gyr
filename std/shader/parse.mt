// std.shader: the Lane Mote parser (docs/shader.md §7–§10).
//
// parse(header, tokens) turns every stage body of a shader into the lane
// AST: statements and expressions in flat tables, linked by index, each
// with its span, every expression typed against the bindings' gpu structs
// and the stage's inputs. What a lane cannot do (data stacks, references,
// host names, calls of anything but the intrinsics, unbounded loops,
// await) is refused at the user's token (error_at).

const UNTYPED_INT: u16 = 0xFFFE     // an integer literal no context has typed yet
const UNTYPED_FLOAT: u16 = 0xFFFD   // a decimal literal likewise
const MAX_BLOCK: usize = 128        // statements of one block

struct P {
    pos: usize,
    l: Lanes,
    scope: [u16; ..MAX_LOCALS],   // the locals in scope, innermost last
    nest: u32,
    stage: usize,
    kind: StageKind,
    depth: u32,                   // blocks open in the stage's body (0: its top)
    loops: u32,                   // for loops open
    outs_set: bool,               // the stage's first Position literal is seen
    end: usize,                   // the index of the stage's End token
    lf32: [u64; ..MAX_LITS],      // an untyped decimal literal's nearest f32
    lfrac: [u64; ..MAX_LITS],     // its digits
    lscale: [u8; ..MAX_LITS],
    lneg: [bool; ..MAX_LITS],
    hint: u16,                    // the type the expression being parsed is wanted as (NONE: none)
    tex: [u8; ..MAX_BINDINGS],    // a texture's use: 1 sampled, 2 read or written as storage
    texsp: [Span; ..MAX_BINDINGS],
}

// The lane AST of every stage of a shader (docs/shader.md §9). toks holds
// each stage's body, h.stages[s].first .. first + count, the last an End.
#[comptime]
pub fn parse(h: &Header, toks: &[Token]) -> Lanes {
    var p = P {
        pos: 0,
        l: Lanes {
            types: h.types,
            fields: h.fields,
            structs: h.structs,
            bindings: h.bindings,
            stages: h.stages,
            params: h.params,
            varyings: [],
            stmts: [],
            kids: [],
            exprs: [],
            args: [],
            lits: [],
            locals: [],
            arms: [],
            pats: [],
        },
        scope: [],
        nest: 0,
        stage: 0,
        kind: StageKind.Compute,
        depth: 0,
        loops: 0,
        outs_set: false,
        end: 0,
        lf32: [],
        lfrac: [],
        lscale: [],
        lneg: [],
        hint: NONE,
        tex: [],
        texsp: [],
    }
    for _ in 0..h.bindings.len() {
        p.tex.push(0)
        p.texsp.push(h.sp)
    }
    for s in 0..h.stages.len() {
        p.stage = s
        p.kind = h.stages[s].kind
        p.pos = h.stages[s].first as usize
        p.end = p.pos + (h.stages[s].count as usize) - 1
        p.depth = 0
        p.loops = 0
        p.outs_set = false
        p.scope.clear()
        stage_body(&mut p, toks)
    }
    finish(&mut p)
    p.l
}

// ---- tokens -------------------------------------------------------------------

#[comptime]
fn at(p: &P, toks: &[Token]) -> Token {
    toks[p.pos]
}

#[comptime]
fn at_punct(p: &P, toks: &[Token], s: &[u8]) -> bool {
    is_punct(&toks[p.pos], s)
}

#[comptime]
fn at_keyword(p: &P, toks: &[Token], s: &[u8]) -> bool {
    is_keyword(&toks[p.pos], s)
}

#[comptime]
fn skip_nl(p: &mut P, toks: &[Token]) {
    while toks[p.pos].kind == Kind.Newline {
        p.pos += 1
    }
}

#[comptime]
fn expected(t: &Token, what: &[u8]) -> never {
    var m = msg("expected ")
    put(&mut m, what)
    put(&mut m, ", found ")
    put_token(&mut m, t)
    fail(t.sp, &m)
}

#[comptime]
fn expect(p: &mut P, toks: &[Token], s: &[u8], what: &[u8]) -> Span {
    let t = toks[p.pos]
    if !is_punct(&t, s) {
        expected(&t, what)
    }
    p.pos += 1
    t.sp
}

#[comptime]
fn span_to(a: Span, b: Span) -> Span {
    Span { file: a.file, start: a.start, end: b.end, line: a.line, col: a.col }
}

#[comptime]
fn open_nest(p: &mut P, sp: Span) {
    p.nest += 1
    if p.nest > MAX_NEST {
        error_at(sp, "this shader nests more than MAX_NEST = 12 blocks and parentheses")
    }
}

// ---- tables -------------------------------------------------------------------

#[comptime]
fn intern(p: &mut P, t: T, sp: Span) -> u16 {
    for i in 0..p.l.types.len() {
        if same_t(p.l.types[i].t, t) {
            return i as u16
        }
    }
    if p.l.types.len() == MAX_TYPES {
        error_at(sp, "this shader has more than MAX_TYPES = 64 types")
    }
    p.l.types.push(layout(&p.l.types, &p.l.structs, t))
    (p.l.types.len() - 1) as u16
}

#[comptime]
fn ty_scalar(p: &mut P, s: Scalar, sp: Span) -> u16 {
    intern(p, T.Scalar(s), sp)
}

#[comptime]
fn new_expr(p: &mut P, e: E, ty: u16, sp: Span) -> u16 {
    if p.l.exprs.len() == MAX_EXPRS {
        error_at(sp, "this shader has more than MAX_EXPRS = 1024 expressions")
    }
    p.l.exprs.push(Expr { e: e, ty: ty, sp: sp })
    (p.l.exprs.len() - 1) as u16
}

#[comptime]
fn new_stmt(p: &mut P, s: S, sp: Span) -> u16 {
    if p.l.stmts.len() == MAX_STMTS {
        error_at(sp, "this shader has more than MAX_STMTS = 512 statements")
    }
    p.l.stmts.push(Stmt { s: s, sp: sp })
    (p.l.stmts.len() - 1) as u16
}

#[comptime]
fn new_lit(p: &mut P, bits: u64, text: &[u8], sp: Span) -> u16 {
    if p.l.lits.len() == MAX_LITS {
        error_at(sp, "this shader has more than MAX_LITS = 256 literals")
    }
    var t: [u8; ..40] = []
    for c in text {
        if t.len() < 40 {
            t.push(c)
        }
    }
    p.l.lits.push(Lit { bits: bits, text: t })
    p.lf32.push(0)
    p.lfrac.push(0)
    p.lscale.push(0)
    p.lneg.push(false)
    (p.l.lits.len() - 1) as u16
}

// The arguments xs as a Range of args.
#[comptime]
fn new_args(p: &mut P, xs: &[u16; ..64], sp: Span) -> Range {
    if p.l.args.len() + xs.len() > MAX_ARGS {
        error_at(sp, "this shader has more than MAX_ARGS = 512 arguments")
    }
    let first = p.l.args.len() as u16
    for x in xs {
        p.l.args.push(x)
    }
    Range { first: first, len: xs.len() as u16 }
}

#[comptime]
fn ty_of(p: &P, e: u16) -> u16 {
    p.l.exprs[e as usize].ty
}

#[comptime]
fn t_of(p: &P, ty: u16) -> T {
    p.l.types[ty as usize].t
}

#[comptime]
fn sp_of(p: &P, e: u16) -> Span {
    p.l.exprs[e as usize].sp
}

#[comptime]
fn untyped(ty: u16) -> bool {
    ty == UNTYPED_INT || ty == UNTYPED_FLOAT
}

// The scalar of a scalar or vector type, with its lanes (1 for a scalar;
// 0: neither).
struct Shape {
    s: Scalar,
    n: u8,
}

#[comptime]
fn shape(p: &P, ty: u16) -> Shape {
    if untyped(ty) || ty == NONE {
        return Shape { s: Scalar.I32, n: 0 }
    }
    match t_of(p, ty) {
        T.Scalar(s) => Shape { s: s, n: 1 },
        T.Vec(s, n) => Shape { s: s, n: n },
        _ => Shape { s: Scalar.I32, n: 0 },
    }
}

#[comptime]
fn is_float(s: Scalar) -> bool {
    s == Scalar.F32
}

#[comptime]
fn is_q(s: Scalar) -> bool {
    match s {
        Scalar.Q(_, _) => true,
        _ => false,
    }
}

#[comptime]
fn is_intg(s: Scalar) -> bool {
    s == Scalar.I32 || s == Scalar.U32
}

#[comptime]
fn is_numeric(s: Scalar) -> bool {
    s != Scalar.Bool
}

// ---- type names for messages ---------------------------------------------------

#[comptime]
pub fn put_scalar(m: &mut Msg, s: Scalar) {
    match s {
        Scalar.Bool => put(m, "bool"),
        Scalar.I32 => put(m, "i32"),
        Scalar.U32 => put(m, "u32"),
        Scalar.F32 => put(m, "f32"),
        Scalar.Q(i, f) => {
            put(m, "q<")
            put_num(m, i as u64)
            put(m, ",")
            put_num(m, f as u64)
            put(m, ">")
        }
    }
}

#[comptime]
pub fn put_type(m: &mut Msg, l: &Lanes, ty: u16) {
    if ty == UNTYPED_INT {
        put(m, "an integer literal")
        return
    }
    if ty == UNTYPED_FLOAT {
        put(m, "a decimal literal")
        return
    }
    match l.types[ty as usize].t {
        T.Void => put(m, "()"),
        T.Scalar(s) => put_scalar(m, s),
        T.Vec(s, n) => {
            put(m, "simd<")
            put_scalar(m, s)
            put(m, ", ")
            put_num(m, n as u64)
            put(m, ">")
        }
        T.Mat(n, k) => {
            put(m, "mat<f32, ")
            put_num(m, n as u64)
            put(m, ", ")
            put_num(m, k as u64)
            put(m, ">")
        }
        T.Array(e, n) => {
            put(m, "[")
            put_type(m, l, e)
            if n != 0 {
                put(m, "; ")
                put_num(m, n as u64)
            }
            put(m, "]")
        }
        T.Struct(k) => put(m, &l.structs[k as usize].name),
        T.Position => put(m, "Position"),
        T.Texture(_) => put(m, "a texture"),
        T.Sampler => put(m, "a sampler"),
    }
}

#[comptime]
fn type_error(p: &P, sp: Span, before: &[u8], ty: u16, after: &[u8]) -> never {
    var m = msg(before)
    put_type(&mut m, &p.l, ty)
    put(&mut m, after)
    fail(sp, &m)
}

// ---- literals -------------------------------------------------------------------

// The nearest f32 of v, its IEEE bits (round to nearest even).
#[comptime]
pub fn f32_of_int(v: i64) -> u64 {
    if v == 0 {
        return 0
    }
    let neg = v < 0
    var m: u64 = if neg { (0 - (v + 1)) as u64 + 1 } else { v as u64 }
    var h: u64 = 0
    while (m >> h) > 1 {
        h += 1
    }
    var mant: u64 = 0
    if h <= 23 {
        mant = m << (23 - h)
    } else {
        let sh = h - 23
        mant = m >> sh
        let rem = m & ((1 << sh) - 1)
        let half: u64 = 1 << (sh - 1)
        if rem > half || (rem == half && (mant & 1) == 1) {
            mant += 1
            if mant == (1 << 24) {
                mant = mant >> 1
                h += 1
            }
        }
    }
    let sign: u64 = if neg { 1 << 31 } else { 0 }
    sign | ((h + 127) << 23) | (mant & 0x7F_FFFF)
}

#[comptime]
fn dec_text(v: i64) -> [u8; ..40] {
    var d: [u8; ..24] = []
    var x: u64 = if v < 0 { (0 - (v + 1)) as u64 + 1 } else { v as u64 }
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var t: [u8; ..40] = []
    if v < 0 {
        t.push(b'-')
    }
    var i = d.len()
    while i > 0 {
        i -= 1
        t.push(d[i])
    }
    t
}

// The literal expression e (untyped) given type ty, a scalar or (a splat)
// a vector of one; its bits and text in that type.
#[comptime]
fn settle(p: &mut P, e: u16, ty: u16) -> u16 {
    let et = ty_of(p, e)
    if !untyped(et) {
        return e
    }
    let sp = sp_of(p, e)
    let sh = shape(p, ty)
    if sh.n == 0 {
        type_error(p, sp, "this literal cannot be ", ty, "")
    }
    let k = match p.l.exprs[e as usize].e {
        E.Lit(k) => k as usize,
        _ => 0,
    }
    let sty = ty_scalar(p, sh.s, sp)
    let raw = p.l.lits[k].bits
    let v = raw as i64
    match sh.s {
        Scalar.Bool => type_error(p, sp, "a number cannot be ", ty, ""),
        Scalar.I32 => {
            if et == UNTYPED_FLOAT {
                error_at(sp, "a decimal literal cannot be i32: write an integer, or 'as i32'")
            }
            if v < -2147483648 || v > 2147483647 {
                error_at(sp, "this literal does not fit i32")
            }
            p.l.lits[k].bits = raw & 0xFFFF_FFFF
        }
        Scalar.U32 => {
            if et == UNTYPED_FLOAT {
                error_at(sp, "a decimal literal cannot be u32: write an integer, or 'as u32'")
            }
            if v < 0 || v > 4294967295 {
                error_at(sp, "this literal does not fit u32")
            }
        }
        Scalar.F32 => {
            if et == UNTYPED_INT {
                p.l.lits[k].bits = f32_of_int(v)
                var t = dec_text(v)
                t.push(b'.')
                t.push(b'0')
                p.l.lits[k].text = t
            } else {
                p.l.lits[k].bits = p.lf32[k]
            }
        }
        Scalar.Q(qi, qf) => {
            let bits = (qi as u64) + (qf as u64)
            let lim: i64 = (1 << (bits - 1)) as i64
            var r: i64 = 0
            if et == UNTYPED_INT {
                r = v * (1 << qf as u64) as i64
            } else {
                var den: u64 = 1
                for _ in 0..p.lscale[k] {
                    den = den * 10
                }
                let num = p.lfrac[k] * (1 << qf as u64)
                let mag = ((2 * num + den) / (2 * den)) as i64
                r = if p.lneg[k] { 0 - mag } else { mag }
            }
            if r < 0 - lim || r >= lim {
                type_error(p, sp, "this literal does not fit ", sty, "")
            }
            p.l.lits[k].bits = (r as u64) & ((1 << bits) - 1)
        }
    }
    p.l.exprs[e as usize].ty = sty
    if sh.n > 1 {
        return new_expr(p, E.Splat(e), ty, sp)
    }
    e
}

// An untyped literal given its default type: i32, or f32 for a decimal.
#[comptime]
fn settle_default(p: &mut P, e: u16) -> u16 {
    let et = ty_of(p, e)
    if et == UNTYPED_INT {
        let t = ty_scalar(p, Scalar.I32, sp_of(p, e))
        return settle(p, e, t)
    }
    if et == UNTYPED_FLOAT {
        let t = ty_scalar(p, Scalar.F32, sp_of(p, e))
        return settle(p, e, t)
    }
    e
}

// e as a value of type want: an untyped literal settled to it, a scalar
// splatted to a vector of its lanes; else the types must be the same.
#[comptime]
fn coerce(p: &mut P, e: u16, want: u16, what: &[u8]) -> u16 {
    var x = settle(p, e, want)
    let got = ty_of(p, x)
    if got == want {
        return x
    }
    let gs = shape(p, got)
    let ws = shape(p, want)
    if gs.n == 1 && ws.n > 1 && same_scalar(gs.s, ws.s) {
        return new_expr(p, E.Splat(x), want, sp_of(p, x))
    }
    var m = msg(what)
    put(&mut m, " is ")
    put_type(&mut m, &p.l, want)
    put(&mut m, ", not ")
    put_type(&mut m, &p.l, got)
    fail(sp_of(p, x), &m)
}

// ---- type syntax -------------------------------------------------------------------

#[comptime]
fn scalar_word(t: &Token) -> Option<Scalar> {
    if is_word(t, "f32") {
        return Some(Scalar.F32)
    }
    if is_word(t, "i32") {
        return Some(Scalar.I32)
    }
    if is_word(t, "u32") {
        return Some(Scalar.U32)
    }
    if is_word(t, "bool") {
        return Some(Scalar.Bool)
    }
    None
}

#[comptime]
fn small_int(p: &mut P, toks: &[Token], lo: u64, hi: u64, what: &[u8]) -> u64 {
    let t = toks[p.pos]
    if t.kind != Kind.Int || t.value < lo || t.value > hi {
        expected(&t, what)
    }
    p.pos += 1
    t.value
}

// A Lane Mote type: f32, i32, u32, bool, q<I,F>, simd<T, N>, mat<f32, N, M>,
// [T; N], a gpu struct's name.
#[comptime]
fn parse_type(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    if is_punct(&t, "&") || is_punct(&t, "&&") {
        error_at(t.sp, "a lane has no references: '&' would point into memory a lane cannot reach; pass values")
    }
    if is_punct(&t, "[") {
        p.pos += 1
        let e = parse_type(p, toks)
        expect(p, toks, ";", "';' and the array's length, as in [f32; 4]")
        let n = toks[p.pos]
        if is_punct(&n, "..") || is_punct(&n, ">..") || is_punct(&n, ">..<") {
            var m = msg("a lane has no data stack: a [T; ")
            put(&mut m, &n.text)
            put(&mut m, if is_punct(&n, "..") { "N] array grows at run time" } else { "] array grows at run time" })
            put(&mut m, "; a lane-local array has a fixed length, [T; N]")
            fail(n.sp, &m)
        }
        let len = small_int(p, toks, 1, 64, "the array's length, 1 to 64")
        expect(p, toks, "]", "']'")
        return intern(p, T.Array(e, len as u32), t.sp)
    }
    if t.kind != Kind.Ident {
        expected(&t, "a type")
    }
    p.pos += 1
    match scalar_word(&t) {
        Some(s) => return ty_scalar(p, s, t.sp),
        None => {}
    }
    if is_word(&t, "q") {
        expect(p, toks, "<", "'<' after q, as in q<8,8>")
        let qi = small_int(p, toks, 1, 32, "q's integer bits")
        expect(p, toks, ",", "','")
        let qf = small_int(p, toks, 0, 31, "q's fraction bits")
        expect(p, toks, ">", "'>'")
        if qi + qf != 16 && qi + qf != 32 {
            error_at(t.sp, "a lane's q<I,F> has 16 or 32 bits in all")
        }
        return ty_scalar(p, Scalar.Q(qi as u8, qf as u8), t.sp)
    }
    if is_word(&t, "simd") {
        expect(p, toks, "<", "'<' after simd, as in simd<f32, 4>")
        let e = parse_type(p, toks)
        expect(p, toks, ",", "','")
        let n = small_int(p, toks, 2, 4, "a vector's lanes, 2 to 4")
        expect(p, toks, ">", "'>'")
        let sh = shape(p, e)
        if sh.n != 1 || sh.s == Scalar.Bool {
            type_error(p, t.sp, "a vector's lanes are f32, i32, u32 or a q<I,F>, not ", e, "")
        }
        return intern(p, T.Vec(sh.s, n as u8), t.sp)
    }
    if is_word(&t, "mat") {
        expect(p, toks, "<", "'<' after mat, as in mat<f32, 4, 4>")
        let e = toks[p.pos]
        if !is_word(&e, "f32") {
            expected(&e, "f32: a matrix holds f32")
        }
        p.pos += 1
        expect(p, toks, ",", "','")
        let n = small_int(p, toks, 2, 4, "a matrix's columns, 2 to 4")
        expect(p, toks, ",", "','")
        let m = small_int(p, toks, 2, 4, "a matrix's rows, 2 to 4")
        expect(p, toks, ">", "'>'")
        return intern(p, T.Mat(n as u8, m as u8), t.sp)
    }
    for k in 0..p.l.structs.len() {
        if same(&p.l.structs[k].name, &t.text) {
            return intern(p, T.Struct(k as u16), t.sp)
        }
    }
    var m = msg("unknown type ")
    put_name(&mut m, &t.text)
    put(&mut m, ": a lane's types are f32, i32, u32, bool, q<I,F>, simd<T, N>, mat<f32, N, M>, [T; N] and the bindings' gpu structs")
    fail(t.sp, &m)
}

// ---- names ---------------------------------------------------------------------------

#[comptime]
fn find_local(p: &P, name: &[u8]) -> u16 {
    var i = p.scope.len()
    while i > 0 {
        i -= 1
        let k = p.scope[i]
        if same(&p.l.locals[k as usize].name, name) {
            return k
        }
    }
    NONE
}

#[comptime]
fn find_param(p: &P, name: &[u8]) -> u16 {
    let r = p.l.stages[p.stage].params
    for i in 0..r.len {
        let k = (r.first + i) as usize
        if same(&p.l.params[k].name, name) {
            return k as u16
        }
    }
    NONE
}

#[comptime]
fn find_binding(p: &P, name: &[u8]) -> u16 {
    for k in 0..p.l.bindings.len() {
        if same(&p.l.bindings[k].name, name) {
            return k as u16
        }
    }
    NONE
}

#[comptime]
fn find_stage(p: &P, name: &[u8]) -> u16 {
    for k in 0..p.l.stages.len() {
        if same(&p.l.stages[k].name, name) {
            return k as u16
        }
    }
    NONE
}

#[comptime]
fn declare(p: &mut P, t: &Token, ty: u16, mutable: bool) -> u16 {
    if find_local(p, &t.text) != NONE || find_param(p, &t.text) != NONE ||
        find_binding(p, &t.text) != NONE {
        var m = msg("")
        put_name(&mut m, &t.text)
        put(&mut m, " is already a local, an input or a binding here; a lane's names are not shadowed")
        fail(t.sp, &m)
    }
    if p.l.locals.len() == MAX_LOCALS {
        error_at(t.sp, "this shader has more than MAX_LOCALS = 64 locals")
    }
    p.l.locals.push(Local { name: t.text, ty: ty, mutable: mutable, sp: t.sp })
    let k = (p.l.locals.len() - 1) as u16
    p.scope.push(k)
    k
}

// What a name a lane cannot use is, refused (docs/shader.md §8).
#[comptime]
fn refuse_name(p: &P, t: &Token, call: bool) -> never {
    var m = msg("")
    put_name(&mut m, &t.text)
    if find_stage(p, &t.text) != NONE {
        put(&mut m, " is a stage of shader ")
        put_name(&mut m, &p.l.stages[p.stage].name)
        m = msg("")
        put_name(&mut m, &t.text)
        put(&mut m, " is a stage: a lane cannot call a stage (no recursion on a GPU)")
        fail(t.sp, &m)
    }
    if call {
        put(&mut m, " is not an intrinsic: a lane calls only the intrinsics (dot, cross, normalize, length, mix, sin, cos, sqrt, abs, floor, min, max, clamp, sample, atomic_add, barrier, subgroup_sum), not host functions")
        fail(t.sp, &m)
    }
    put(&mut m, " is not a binding, a stage input or a local of this shader: a lane cannot reach host memory (bind it as a uniform or storage buffer)")
    fail(t.sp, &m)
}

// ---- expressions ---------------------------------------------------------------------

#[comptime]
fn parse_expr(p: &mut P, toks: &[Token]) -> u16 {
    parse_or(p, toks)
}

// An expression wanted as type hint (NONE: no type is wanted): what types
// literals that meet nothing else (docs/shader.md §7.2).
#[comptime]
fn parse_hinted(p: &mut P, toks: &[Token], hint: u16) -> u16 {
    let saved = p.hint
    p.hint = hint
    let e = parse_or(p, toks)
    p.hint = saved
    e
}

// The hint of an array literal's elements: the wanted array's element type.
#[comptime]
fn elem_hint(p: &P) -> u16 {
    if p.hint == NONE || untyped(p.hint) {
        return NONE
    }
    match t_of(p, p.hint) {
        T.Array(e, _) => e,
        _ => NONE,
    }
}

#[comptime]
fn want_bool(p: &mut P, e: u16, what: &[u8]) -> u16 {
    let t = ty_of(p, e)
    if untyped(t) || shape(p, t).n != 1 || shape(p, t).s != Scalar.Bool {
        var m = msg(what)
        put(&mut m, " takes a bool, not ")
        put_type(&mut m, &p.l, t)
        fail(sp_of(p, e), &m)
    }
    e
}

#[comptime]
fn parse_or(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_and(p, toks)
    while at_punct(p, toks, "||") {
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_and(p, toks)
        a = want_bool(p, a, "'||'")
        want_bool(p, b, "'||'")
        let bt = ty_scalar(p, Scalar.Bool, sp_of(p, a))
        a = new_expr(p, E.Binary(Bin.LOr, a, b), bt, span_to(sp_of(p, a), sp_of(p, b)))
    }
    a
}

#[comptime]
fn parse_and(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_cmp(p, toks)
    while at_punct(p, toks, "&&") {
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_cmp(p, toks)
        a = want_bool(p, a, "'&&'")
        want_bool(p, b, "'&&'")
        let bt = ty_scalar(p, Scalar.Bool, sp_of(p, a))
        a = new_expr(p, E.Binary(Bin.LAnd, a, b), bt, span_to(sp_of(p, a), sp_of(p, b)))
    }
    a
}

#[comptime]
fn cmp_op(t: &Token) -> Option<Bin> {
    if t.kind != Kind.Punct {
        return None
    }
    if same(&t.text, "==") { return Some(Bin.Eq) }
    if same(&t.text, "!=") { return Some(Bin.Ne) }
    if same(&t.text, "<") { return Some(Bin.Lt) }
    if same(&t.text, "<=") { return Some(Bin.Le) }
    if same(&t.text, ">") { return Some(Bin.Gt) }
    if same(&t.text, ">=") { return Some(Bin.Ge) }
    None
}

#[comptime]
fn parse_cmp(p: &mut P, toks: &[Token]) -> u16 {
    let a = parse_bitor(p, toks)
    match cmp_op(&toks[p.pos]) {
        Some(op) => {
            let opsp = toks[p.pos].sp
            p.pos += 1
            skip_nl(p, toks)
            let b = parse_bitor(p, toks)
            match cmp_op(&toks[p.pos]) {
                Some(_) => error_at(toks[p.pos].sp, "comparisons do not chain: write a < b && b < c"),
                None => {}
            }
            return binary(p, op, a, b, opsp)
        }
        None => {}
    }
    a
}

#[comptime]
fn parse_bitor(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_xor(p, toks)
    while at_punct(p, toks, "|") {
        let sp = toks[p.pos].sp
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_xor(p, toks)
        a = binary(p, Bin.Or, a, b, sp)
    }
    a
}

#[comptime]
fn parse_xor(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_bitand(p, toks)
    while at_punct(p, toks, "^") {
        let sp = toks[p.pos].sp
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_bitand(p, toks)
        a = binary(p, Bin.Xor, a, b, sp)
    }
    a
}

#[comptime]
fn parse_bitand(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_shift(p, toks)
    while at_punct(p, toks, "&") {
        let sp = toks[p.pos].sp
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_shift(p, toks)
        a = binary(p, Bin.And, a, b, sp)
    }
    a
}

#[comptime]
fn parse_shift(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_add(p, toks)
    loop {
        let t = toks[p.pos]
        let op = if is_punct(&t, "<<") { Bin.Shl } else if is_punct(&t, ">>") { Bin.Shr } else { break }
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_add(p, toks)
        a = binary(p, op, a, b, t.sp)
    }
    a
}

#[comptime]
fn parse_add(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_mul(p, toks)
    loop {
        let t = toks[p.pos]
        let op = if is_punct(&t, "+") { Bin.Add } else if is_punct(&t, "-") { Bin.Sub } else { break }
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_mul(p, toks)
        a = binary(p, op, a, b, t.sp)
    }
    a
}

#[comptime]
fn parse_mul(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_cast(p, toks)
    loop {
        let t = toks[p.pos]
        let op = if is_punct(&t, "*") { Bin.Mul } else if is_punct(&t, "/") { Bin.Div } else if is_punct(&t, "%") { Bin.Rem } else { break }
        p.pos += 1
        skip_nl(p, toks)
        let b = parse_cast(p, toks)
        a = binary(p, op, a, b, t.sp)
    }
    a
}

#[comptime]
fn parse_cast(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_unary(p, toks)
    while at_keyword(p, toks, "as") {
        let sp = toks[p.pos].sp
        p.pos += 1
        let ty = parse_type(p, toks)
        a = settle_default(p, a)
        let src = shape(p, ty_of(p, a))
        let to = shape(p, ty)
        if src.n == 0 || to.n == 0 || src.n != to.n {
            var m = msg("'as' converts between scalars, or vectors of the same lanes: ")
            put_type(&mut m, &p.l, ty_of(p, a))
            put(&mut m, " as ")
            put_type(&mut m, &p.l, ty)
            fail(sp, &m)
        }
        if ty_of(p, a) != ty {
            a = new_expr(p, E.Convert(a), ty, span_to(sp_of(p, a), toks[p.pos - 1].sp))
        }
    }
    a
}

#[comptime]
fn parse_unary(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    if is_punct(&t, "-") {
        p.pos += 1
        let a = parse_unary(p, toks)
        let at = ty_of(p, a)
        if untyped(at) {
            // a negative literal: folded into it
            let k = match p.l.exprs[a as usize].e {
                E.Lit(k) => k as usize,
                _ => 0,
            }
            if at == UNTYPED_INT {
                p.l.lits[k].bits = (0 - (p.l.lits[k].bits as i64)) as u64
                p.l.lits[k].text = dec_text(p.l.lits[k].bits as i64)
            } else {
                p.lneg[k] = !p.lneg[k]
                p.lf32[k] = p.lf32[k] ^ (1 << 31)
                var tx: [u8; ..40] = []
                if p.lneg[k] {
                    tx.push(b'-')
                }
                let src = p.l.lits[k].text
                for c in &src {
                    if c != b'-' && tx.len() < 40 {
                        tx.push(c)
                    }
                }
                p.l.lits[k].text = tx
            }
            p.l.exprs[a as usize].sp = span_to(t.sp, sp_of(p, a))
            return a
        }
        let sh = shape(p, at)
        match t_of(p, at) {
            T.Mat(_, _) => {}
            _ => {
                if sh.n == 0 || sh.s == Scalar.Bool {
                    type_error(p, t.sp, "unary '-' takes a number, not ", at, "")
                }
            }
        }
        return new_expr(p, E.Unary(Un.Neg, a), at, span_to(t.sp, sp_of(p, a)))
    }
    if is_punct(&t, "!") {
        p.pos += 1
        let a = parse_unary(p, toks)
        want_bool(p, a, "'!'")
        return new_expr(p, E.Unary(Un.Not, a), ty_of(p, a), span_to(t.sp, sp_of(p, a)))
    }
    if is_punct(&t, "~") {
        p.pos += 1
        var a = parse_unary(p, toks)
        a = settle_default(p, a)
        let sh = shape(p, ty_of(p, a))
        if sh.n == 0 || !is_intg(sh.s) {
            type_error(p, t.sp, "'~' takes an integer, not ", ty_of(p, a), "")
        }
        return new_expr(p, E.Unary(Un.Inv, a), ty_of(p, a), span_to(t.sp, sp_of(p, a)))
    }
    if is_punct(&t, "&") || is_punct(&t, "&&") {
        error_at(t.sp, "a lane has no references: '&' would point into memory a lane cannot reach; pass values")
    }
    if is_punct(&t, "*") {
        error_at(t.sp, "a lane has no references or pointers to read through: '*'")
    }
    if is_keyword(&t, "await") {
        error_at(t.sp, "a lane cannot await: a GPU invocation runs to its end without waiting")
    }
    if is_keyword(&t, "spawn") {
        error_at(t.sp, "a lane cannot spawn: a GPU invocation runs to its end on its own")
    }
    if is_keyword(&t, "select") {
        error_at(t.sp, "a lane cannot select: a GPU invocation runs to its end without waiting")
    }
    if is_keyword(&t, "async") {
        error_at(t.sp, "a lane cannot await: a GPU invocation runs to its end without waiting ('async')")
    }
    parse_postfix(p, toks)
}

// The binary operator op of a and b, typed (docs/shader.md §7.4).
#[comptime]
fn binary(p: &mut P, op: Bin, a0: u16, b0: u16, sp: Span) -> u16 {
    var a = a0
    var b = b0
    let all = span_to(sp_of(p, a), sp_of(p, b))
    var ta = ty_of(p, a)
    var tb = ty_of(p, b)
    // literals take the other side's type; two literals their default (a
    // decimal makes both f32)
    let hs = shape(p, p.hint)
    if untyped(ta) && untyped(tb) && p.hint != NONE && hs.n > 0 && is_numeric(hs.s) &&
        !(hs.s == Scalar.I32 && ta == UNTYPED_FLOAT) && !(hs.s == Scalar.U32 && ta == UNTYPED_FLOAT) &&
        !(is_intg(hs.s) && tb == UNTYPED_FLOAT) {
        // two literals where the context wants a type: that type's lanes
        let st = ty_scalar(p, hs.s, sp)
        a = settle(p, a, st)
        b = settle(p, b, st)
    } else if untyped(ta) && untyped(tb) {
        if ta == UNTYPED_FLOAT || tb == UNTYPED_FLOAT {
            let f = ty_scalar(p, Scalar.F32, sp)
            a = settle(p, a, f)
            b = settle(p, b, f)
        } else {
            a = settle_default(p, a)
            b = settle_default(p, b)
        }
    } else if untyped(ta) {
        let s = shape(p, tb)
        if s.n > 0 && !(op == Bin.Shl || op == Bin.Shr) {
            let st = ty_scalar(p, s.s, sp)
            a = settle(p, a, st)
        } else {
            a = settle_default(p, a)
        }
    } else if untyped(tb) {
        let s = shape(p, ta)
        if s.n > 0 {
            let st = ty_scalar(p, s.s, sp)
            b = settle(p, b, st)
        } else {
            b = settle_default(p, b)
        }
    }
    ta = ty_of(p, a)
    tb = ty_of(p, b)
    let sa = shape(p, ta)
    let sb = shape(p, tb)
    // a shift's count: an integer, i32 or u32 whatever the value's type, a
    // scalar or as many lanes
    if op == Bin.Shl || op == Bin.Shr {
        if sa.n == 0 || !is_intg(sa.s) || sb.n == 0 || !is_intg(sb.s) || (sb.n != 1 && sb.n != sa.n) {
            var m = msg("")
            put_binop(&mut m, op)
            put(&mut m, " shifts an integer by an integer: not ")
            put_type(&mut m, &p.l, ta)
            put(&mut m, " by ")
            put_type(&mut m, &p.l, tb)
            fail(sp, &m)
        }
        if sb.n == 1 && sa.n > 1 {
            let vt = intern(p, T.Vec(sb.s, sa.n), sp)
            b = new_expr(p, E.Splat(b), vt, sp_of(p, b))
        }
        return new_expr(p, E.Binary(op, a, b), ta, all)
    }
    // matrices
    match t_of(p, ta) {
        T.Mat(n, m) => {
            if op == Bin.Mul {
                match t_of(p, tb) {
                    T.Vec(s, k) => {
                        if s == Scalar.F32 && k == n {
                            let r = intern(p, T.Vec(Scalar.F32, m), sp)
                            return new_expr(p, E.Binary(op, a, b), r, all)
                        }
                    }
                    T.Mat(k, j) => {
                        if j == n {
                            let r = intern(p, T.Mat(k, m), sp)
                            return new_expr(p, E.Binary(op, a, b), r, all)
                        }
                    }
                    T.Scalar(s) => {
                        if s == Scalar.F32 {
                            return new_expr(p, E.Binary(op, a, b), ta, all)
                        }
                    }
                    _ => {}
                }
            } else if (op == Bin.Add || op == Bin.Sub) && ta == tb {
                return new_expr(p, E.Binary(op, a, b), ta, all)
            }
            var m = msg("a matrix multiplies a vector of its columns, a matrix or an f32, and adds a matrix of its shape: not ")
            put_type(&mut m, &p.l, ta)
            put(&mut m, " and ")
            put_type(&mut m, &p.l, tb)
            fail(sp, &m)
        }
        _ => {}
    }
    if sa.n == 0 || sb.n == 0 || !same_scalar(sa.s, sb.s) || (sa.n != sb.n && sa.n != 1 && sb.n != 1) {
        var m = msg("")
        put_binop(&mut m, op)
        put(&mut m, " takes two operands of one type (or a vector and its lane type): not ")
        put_type(&mut m, &p.l, ta)
        put(&mut m, " and ")
        put_type(&mut m, &p.l, tb)
        fail(sp, &m)
    }
    if op == Bin.Eq || op == Bin.Ne || op == Bin.Lt || op == Bin.Le || op == Bin.Gt || op == Bin.Ge {
        if sa.n != 1 || sb.n != 1 {
            error_at(sp, "a lane compares scalars: it has no vector of bools at 1.0 (use min, max or mix)")
        }
        if sa.s == Scalar.Bool && op != Bin.Eq && op != Bin.Ne {
            error_at(sp, "bools are compared with == and != only")
        }
        let bt = ty_scalar(p, Scalar.Bool, sp)
        return new_expr(p, E.Binary(op, a, b), bt, all)
    }
    if sa.s == Scalar.Bool {
        var m = msg("")
        put_binop(&mut m, op)
        put(&mut m, " takes numbers, not bool (use && and || on bools)")
        fail(sp, &m)
    }
    let bits = op == Bin.And || op == Bin.Or || op == Bin.Xor || op == Bin.Shl || op == Bin.Shr ||
        op == Bin.Rem
    if bits && !is_intg(sa.s) {
        var m = msg("")
        put_binop(&mut m, op)
        put(&mut m, " takes integers, not ")
        put_type(&mut m, &p.l, ta)
        fail(sp, &m)
    }
    // a vector and a scalar: the scalar splatted
    var rt = ta
    if sa.n == 1 && sb.n > 1 {
        a = new_expr(p, E.Splat(a), tb, sp_of(p, a))
        rt = tb
    } else if sb.n == 1 && sa.n > 1 {
        b = new_expr(p, E.Splat(b), ta, sp_of(p, b))
    }
    new_expr(p, E.Binary(op, a, b), rt, all)
}

#[comptime]
pub fn put_binop(m: &mut Msg, op: Bin) {
    put(m, match op {
        Bin.Add => "'+'",
        Bin.Sub => "'-'",
        Bin.Mul => "'*'",
        Bin.Div => "'/'",
        Bin.Rem => "'%'",
        Bin.And => "'&'",
        Bin.Or => "'|'",
        Bin.Xor => "'^'",
        Bin.Shl => "'<<'",
        Bin.Shr => "'>>'",
        Bin.Eq => "'=='",
        Bin.Ne => "'!='",
        Bin.Lt => "'<'",
        Bin.Le => "'<='",
        Bin.Gt => "'>'",
        Bin.Ge => "'>='",
        Bin.LAnd => "'&&'",
        Bin.LOr => "'||'",
    })
}

// v.xyzw: the lanes a swizzle names, sel and count; count 0 when the
// name is no swizzle.
struct Swz {
    sel: u8,
    count: u8,
}

#[comptime]
fn swizzle(name: &[u8], lanes: u8) -> Swz {
    if name.len() == 0 || name.len() > 4 {
        return Swz { sel: 0, count: 0 }
    }
    var sel: u8 = 0
    for j in 0..name.len() {
        let c = name[j]
        let k: u8 = if c == b'x' || c == b'r' { 0 } else if c == b'y' || c == b'g' { 1 } else if c == b'z' || c == b'b' { 2 } else if c == b'w' || c == b'a' { 3 } else { 9 }
        if k >= lanes {
            return Swz { sel: 0, count: 0 }
        }
        sel = sel | (k << (2 * j as u8))
    }
    Swz { sel: sel, count: name.len() as u8 }
}

#[comptime]
fn parse_postfix(p: &mut P, toks: &[Token]) -> u16 {
    var a = parse_primary(p, toks)
    loop {
        let t = toks[p.pos]
        if is_punct(&t, ".") {
            p.pos += 1
            let n = toks[p.pos]
            if n.kind != Kind.Ident && n.kind != Kind.Int {
                expected(&n, "a field or lanes after '.'")
            }
            p.pos += 1
            let call = at_punct(p, toks, "(")
            if call {
                a = method(p, toks, a, &n)
                continue
            }
            let at = ty_of(p, a)
            if untyped(at) {
                expected(&n, "a value before '.', not a literal")
            }
            match t_of(p, at) {
                T.Struct(k) => {
                    let s = p.l.structs[k as usize]
                    var found = false
                    for i in 0..s.fields.len {
                        let f = (s.fields.first + i) as usize
                        if same(&p.l.fields[f].name, &n.text) {
                            a = new_expr(p, E.Field(a, f as u16), p.l.fields[f].ty, span_to(sp_of(p, a), n.sp))
                            found = true
                            break
                        }
                    }
                    if !found {
                        var m = msg("")
                        put(&mut m, &s.name)
                        put(&mut m, " has no field ")
                        put_name(&mut m, &n.text)
                        fail(n.sp, &m)
                    }
                }
                T.Vec(s, lanes) => {
                    let w = swizzle(&n.text, lanes)
                    if w.count == 0 {
                        var m = msg("")
                        put_name(&mut m, &n.text)
                        put(&mut m, " is no lanes of ")
                        put_type(&mut m, &p.l, at)
                        put(&mut m, ": a swizzle names 1 to 4 of x, y, z, w (or r, g, b, a) below its width")
                        fail(n.sp, &m)
                    }
                    let rt = if w.count == 1 { ty_scalar(p, s, n.sp) } else { intern(p, T.Vec(s, w.count), n.sp) }
                    a = new_expr(p, E.Swizzle(a, w.count, w.sel), rt, span_to(sp_of(p, a), n.sp))
                }
                _ => {
                    var m = msg("")
                    put_type(&mut m, &p.l, at)
                    put(&mut m, " has no field ")
                    put_name(&mut m, &n.text)
                    fail(n.sp, &m)
                }
            }
            continue
        }
        if is_punct(&t, "[") {
            p.pos += 1
            open_nest(p, t.sp)
            skip_nl(p, toks)
            var i = parse_hinted(p, toks, NONE)
            skip_nl(p, toks)
            let close = expect(p, toks, "]", "']'")
            p.nest -= 1
            if untyped(ty_of(p, i)) {
                let u = ty_scalar(p, Scalar.U32, t.sp)
                i = settle(p, i, u)
            }
            let ish = shape(p, ty_of(p, i))
            if ish.n != 1 || !is_intg(ish.s) {
                type_error(p, sp_of(p, i), "an index is i32 or u32, not ", ty_of(p, i), "")
            }
            let at = ty_of(p, a)
            let rt = match t_of(p, at) {
                T.Array(e, _) => e,
                T.Mat(_, m) => intern(p, T.Vec(Scalar.F32, m), t.sp),
                T.Vec(s, _) => ty_scalar(p, s, t.sp),
                _ => type_error(p, t.sp, "", at, " cannot be indexed: a lane indexes a storage buffer, a local array, a matrix or a vector"),
            }
            a = new_expr(p, E.Index(a, i), rt, span_to(sp_of(p, a), close))
            continue
        }
        if is_punct(&t, "?") {
            error_at(t.sp, "a lane has no '?': it has no Option or Result, and nothing to return early to")
        }
        if is_punct(&t, "(") {
            error_at(t.sp, "an indirect call: a lane calls only the intrinsics, by name")
        }
        break
    }
    a
}

// The arguments of a call, its '(' at toks[p.pos]: each expression, up to 8.
#[comptime]
fn call_args(p: &mut P, toks: &[Token]) -> [u16; ..64] {
    let open = expect(p, toks, "(", "'('")
    open_nest(p, open)
    var xs: [u16; ..64] = []
    skip_nl(p, toks)
    while !at_punct(p, toks, ")") {
        if xs.len() == 16 {
            error_at(toks[p.pos].sp, "a call takes at most 16 arguments here")
        }
        xs.push(parse_hinted(p, toks, NONE))
        skip_nl(p, toks)
        if !at_punct(p, toks, ",") {
            break
        }
        p.pos += 1
        skip_nl(p, toks)
    }
    expect(p, toks, ")", "')' after the arguments")
    p.nest -= 1
    xs
}

// b.len(), t.read(c), t.write(c, v); push and pop refused.
#[comptime]
fn method(p: &mut P, toks: &[Token], a: u16, n: &Token) -> u16 {
    if is_word(n, "push") || is_word(n, "pop") || is_word(n, "clear") || is_word(n, "extend") {
        var m = msg("a lane has no data stack: ")
        put_name(&mut m, &n.text)
        put(&mut m, " grows or shrinks an array at run time; a lane-local array has a fixed length, [T; N]")
        fail(n.sp, &m)
    }
    let bk = match p.l.exprs[a as usize].e {
        E.Bind(k) => k as u16,
        _ => NONE,
    }
    let start = sp_of(p, a)
    var xs = call_args(p, toks)
    let all = span_to(start, toks[p.pos - 1].sp)
    if bk != NONE && p.l.bindings[bk as usize].kind == BindKind.Storage && is_word(n, "len") {
        if xs.len() != 0 {
            error_at(n.sp, "len() takes no arguments")
        }
        let u = ty_scalar(p, Scalar.U32, n.sp)
        return new_expr(p, E.Len(bk as u8), u, all)
    }
    if bk != NONE && p.l.bindings[bk as usize].kind == BindKind.Texture &&
        (is_word(n, "read") || is_word(n, "write")) {
        let w = is_word(n, "write")
        let fmt = match t_of(p, p.l.bindings[bk as usize].ty) {
            T.Texture(f) => f,
            _ => Format.F32x4,
        }
        if xs.len() != (if w { 2 } else { 1 }) {
            error_at(n.sp, if w { "write takes a coordinate and a value: t.write(c, v)" } else { "read takes a coordinate: t.read(c)" })
        }
        let c = xs[0]
        let csh = shape(p, ty_of(p, c))
        if csh.n != 2 || !is_intg(csh.s) {
            type_error(p, sp_of(p, c), "a texture's coordinate is simd<u32, 2> or simd<i32, 2>, not ", ty_of(p, c), "")
        }
        let vt = format_value(p, fmt, n.sp)
        use_texture(p, bk, 2, n.sp)
        if w {
            xs[1] = coerce(p, xs[1], vt, "the value written")
            p.l.bindings[bk as usize].writable = true
            let r = new_args(p, &[a, xs[0], xs[1]], n.sp)
            let v = intern(p, T.Void, n.sp)
            return new_expr(p, E.Call(Intr.Write, r), v, all)
        }
        let r = new_args(p, &[a, xs[0]], n.sp)
        return new_expr(p, E.Call(Intr.Read, r), vt, all)
    }
    var m = msg("")
    put_type(&mut m, &p.l, ty_of(p, a))
    put(&mut m, " has no method ")
    put_name(&mut m, &n.text)
    put(&mut m, " in a lane (a storage buffer has len(), a texture read() and write())")
    fail(n.sp, &m)
}

#[comptime]
fn format_value(p: &mut P, f: Format, sp: Span) -> u16 {
    match f {
        Format.F32x4 => intern(p, T.Vec(Scalar.F32, 4), sp),
        Format.U8x4 => intern(p, T.Vec(Scalar.F32, 4), sp),
        Format.F32 => ty_scalar(p, Scalar.F32, sp),
        Format.U32 => ty_scalar(p, Scalar.U32, sp),
    }
}

// A texture used as sampled (1) or as storage (2); both is an error.
#[comptime]
fn use_texture(p: &mut P, k: u16, how: u8, sp: Span) {
    let was = p.tex[k as usize]
    if was != 0 && was != how {
        var m = msg("texture ")
        put_name(&mut m, &p.l.bindings[k as usize].name)
        put(&mut m, if how == 1 { " is sampled here and read or written as storage" } else { " is read or written as storage here and sampled" })
        put(&mut m, " elsewhere; a texture is one or the other")
        error_note(sp, &m.s, p.texsp[k as usize], "the other use is here")
    }
    p.tex[k as usize] = how
    p.texsp[k as usize] = sp
    if how == 1 {
        p.l.bindings[k as usize].sampled = true
    }
}

#[comptime]
fn parse_primary(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    match t.kind {
        Kind.Int => {
            p.pos += 1
            let k = new_lit(p, t.value, &dec_text(t.value as i64), t.sp)
            return new_expr(p, E.Lit(k), UNTYPED_INT, t.sp)
        }
        Kind.Float => {
            p.pos += 1
            let k = new_lit(p, t.value, &t.text, t.sp)
            p.lf32[k as usize] = t.value
            p.lfrac[k as usize] = t.frac
            p.lscale[k as usize] = t.scale
            return new_expr(p, E.Lit(k), UNTYPED_FLOAT, t.sp)
        }
        Kind.Literal => error_at(t.sp, "a lane has no strings or bytes: it computes with numbers, bools and vectors"),
        Kind.Keyword => {
            if is_keyword(&t, "true") || is_keyword(&t, "false") {
                p.pos += 1
                let v: u64 = if is_keyword(&t, "true") { 1 } else { 0 }
                let k = new_lit(p, v, &t.text, t.sp)
                let bt = ty_scalar(p, Scalar.Bool, t.sp)
                return new_expr(p, E.Lit(k), bt, t.sp)
            }
            if is_keyword(&t, "await") {
                error_at(t.sp, "a lane cannot await: a GPU invocation runs to its end without waiting")
            }
            if is_keyword(&t, "if") || is_keyword(&t, "match") {
                error_at(t.sp, "a lane's if and match are statements, not values: assign a var in each branch")
            }
            expected(&t, "a value")
        }
        Kind.Punct => {
            if is_punct(&t, "(") {
                p.pos += 1
                open_nest(p, t.sp)
                skip_nl(p, toks)
                let e = parse_expr(p, toks)
                skip_nl(p, toks)
                if at_punct(p, toks, ",") {
                    error_at(toks[p.pos].sp, "a lane has no tuples: use a vector, simd(a, b)")
                }
                let close = expect(p, toks, ")", "')'")
                p.nest -= 1
                p.l.exprs[e as usize].sp = span_to(t.sp, close)
                return e
            }
            if is_punct(&t, "[") {
                return array_lit(p, toks)
            }
            if is_punct(&t, "|") || is_punct(&t, "||") {
                error_at(t.sp, "a lane has no closures")
            }
            expected(&t, "a value")
        }
        Kind.Ident => {}
        _ => expected(&t, "a value"),
    }
    p.pos += 1
    let call = at_punct(p, toks, "(")
    if call {
        return call_named(p, toks, &t)
    }
    if at_punct(p, toks, "{") {
        if is_word(&t, "Position") {
            return position_lit(p, toks, &t)
        }
        for k in 0..p.l.structs.len() {
            if same(&p.l.structs[k].name, &t.text) {
                return struct_lit(p, toks, &t, k as u16)
            }
        }
    }
    let l = find_local(p, &t.text)
    if l != NONE {
        return new_expr(p, E.Local(l), p.l.locals[l as usize].ty, t.sp)
    }
    let pm = find_param(p, &t.text)
    if pm != NONE {
        return new_expr(p, E.Param(pm), p.l.params[pm as usize].ty, t.sp)
    }
    let b = find_binding(p, &t.text)
    if b != NONE {
        let bd = p.l.bindings[b as usize]
        if bd.kind == BindKind.Sampler || bd.kind == BindKind.Texture {
            let next = toks[p.pos]
            if !is_punct(&next, ".") && !is_punct(&next, ",") && !is_punct(&next, ")") {
                var m = msg("")
                put_name(&mut m, &t.text)
                put(&mut m, " is a texture or sampler: it is used through sample(), read() and write()")
                fail(t.sp, &m)
            }
        }
        return new_expr(p, E.Bind(b as u8), bd.ty, t.sp)
    }
    refuse_name(p, &t, false)
}

// [a, b, c] or [e; N]: a lane-local array.
#[comptime]
fn array_lit(p: &mut P, toks: &[Token]) -> u16 {
    let open = expect(p, toks, "[", "'['")
    open_nest(p, open)
    skip_nl(p, toks)
    var xs: [u16; ..64] = []
    if at_punct(p, toks, "]") {
        error_at(open, "an empty array: a lane-local array has 1 to 64 elements")
    }
    let first = parse_hinted(p, toks, elem_hint(p))
    xs.push(first)
    skip_nl(p, toks)
    if at_punct(p, toks, ";") {
        p.pos += 1
        let n = toks[p.pos]
        if is_punct(&n, "..") || is_punct(&n, ">..") {
            error_at(n.sp, "a lane has no data stack: a lane-local array has a fixed length, [T; N]")
        }
        let count = small_int(p, toks, 1, 64, "the array's length, 1 to 64")
        for _ in 1..count {
            xs.push(first)
        }
    } else {
        while at_punct(p, toks, ",") {
            p.pos += 1
            skip_nl(p, toks)
            if at_punct(p, toks, "]") {
                break
            }
            if xs.len() == 64 {
                error_at(toks[p.pos].sp, "an array literal has at most 64 elements")
            }
            xs.push(parse_hinted(p, toks, elem_hint(p)))
            skip_nl(p, toks)
        }
    }
    let close = expect(p, toks, "]", "']' or ','")
    p.nest -= 1
    // the elements' type: the first typed one's, literals settled to it
    var et = NONE
    for x in &xs {
        if !untyped(ty_of(p, x)) {
            et = ty_of(p, x)
            break
        }
    }
    for i in 0..xs.len() {
        if et == NONE {
            xs[i] = settle_default(p, xs[i])
            et = ty_of(p, xs[i])
        } else {
            xs[i] = coerce(p, xs[i], et, "an element of this array")
        }
    }
    let at = intern(p, T.Array(et, xs.len() as u32), open)
    let r = new_args(p, &xs, open)
    new_expr(p, E.Construct(r), at, span_to(open, close))
}

// S { f: e, ... }: every field of gpu struct k once, in field order in the AST.
#[comptime]
fn struct_lit(p: &mut P, toks: &[Token], t: &Token, k: u16) -> u16 {
    let open = expect(p, toks, "{", "'{'")
    open_nest(p, open)
    let s = p.l.structs[k as usize]
    var vals: [u16; ..64] = []
    for _ in 0..s.fields.len {
        vals.push(NONE)
    }
    skip_nl(p, toks)
    while !at_punct(p, toks, "}") {
        let n = toks[p.pos]
        if n.kind != Kind.Ident {
            expected(&n, "a field name")
        }
        p.pos += 1
        expect(p, toks, ":", "':' after the field's name")
        skip_nl(p, toks)
        var fi = NONE
        for i in 0..s.fields.len {
            if same(&p.l.fields[(s.fields.first + i) as usize].name, &n.text) {
                fi = i
            }
        }
        if fi == NONE {
            var m = msg("")
            put(&mut m, &s.name)
            put(&mut m, " has no field ")
            put_name(&mut m, &n.text)
            fail(n.sp, &m)
        }
        if vals[fi as usize] != NONE {
            var m = msg("field ")
            put_name(&mut m, &n.text)
            put(&mut m, " is given twice")
            fail(n.sp, &m)
        }
        let e = parse_hinted(p, toks, p.l.fields[(s.fields.first + fi) as usize].ty)
        vals[fi as usize] = coerce(p, e, p.l.fields[(s.fields.first + fi) as usize].ty, "this field")
        skip_nl(p, toks)
        if !at_punct(p, toks, ",") {
            break
        }
        p.pos += 1
        skip_nl(p, toks)
    }
    let close = expect(p, toks, "}", "'}' or ','")
    p.nest -= 1
    for i in 0..s.fields.len {
        if vals[i as usize] == NONE {
            var m = msg("")
            put(&mut m, &s.name)
            put(&mut m, " literal needs field ")
            put_name(&mut m, &p.l.fields[(s.fields.first + i) as usize].name)
            fail(t.sp, &m)
        }
    }
    let r = new_args(p, &vals, t.sp)
    let st = intern(p, T.Struct(k), t.sp)
    new_expr(p, E.Construct(r), st, span_to(t.sp, close))
}

// Position { clip: e, @name: e, ... }: a vertex stage's result.
#[comptime]
fn position_lit(p: &mut P, toks: &[Token], t: &Token) -> u16 {
    if p.kind != StageKind.Vertex {
        error_at(t.sp, "Position is a vertex stage's result")
    }
    let open = expect(p, toks, "{", "'{'")
    open_nest(p, open)
    var clip = NONE
    var vals: [u16; ..64] = []
    for _ in 0..MAX_VARYINGS {
        vals.push(NONE)
    }
    var outs: u32 = 0
    skip_nl(p, toks)
    while !at_punct(p, toks, "}") {
        let at_sign = at_punct(p, toks, "@")
        if at_sign {
            p.pos += 1
        }
        let n = toks[p.pos]
        if n.kind != Kind.Ident {
            expected(&n, "clip or an @varying")
        }
        p.pos += 1
        expect(p, toks, ":", "':' after the field's name")
        skip_nl(p, toks)
        var want = NONE
        if !at_sign {
            want = intern(p, T.Vec(Scalar.F32, 4), n.sp)
        }
        let e0 = parse_hinted(p, toks, want)
        if !at_sign {
            if !is_word(&n, "clip") {
                var m = msg("Position has the field clip and @varyings, not ")
                put_name(&mut m, &n.text)
                put(&mut m, " (a varying is written @name)")
                fail(n.sp, &m)
            }
            if clip != NONE {
                error_at(n.sp, "field 'clip' is given twice")
            }
            let v4 = intern(p, T.Vec(Scalar.F32, 4), n.sp)
            clip = coerce(p, e0, v4, "clip")
        } else {
            let e = settle_default(p, e0)
            let et = ty_of(p, e)
            let sh = shape(p, et)
            if sh.n == 0 || !(sh.s == Scalar.F32 || is_intg(sh.s)) {
                type_error(p, sp_of(p, e), "a varying is f32, i32, u32 or a vector of them, not ", et, "")
            }
            let v = varying(p, &n, et)
            if (outs >> v) & 1 == 1 {
                var m = msg("varying ")
                put_name(&mut m, &n.text)
                put(&mut m, " is given twice")
                fail(n.sp, &m)
            }
            outs = outs | (1 << v)
            vals[v as usize] = e
        }
        skip_nl(p, toks)
        if !at_punct(p, toks, ",") {
            break
        }
        p.pos += 1
        skip_nl(p, toks)
    }
    let close = expect(p, toks, "}", "'}' or ','")
    p.nest -= 1
    if clip == NONE {
        error_at(t.sp, "a Position needs clip, the clip-space position: Position { clip: simd(x, y, z, w), … }")
    }
    let st = p.stage
    if p.outs_set && p.l.stages[st].outs != outs {
        error_at(t.sp, "every Position of a vertex stage writes the same @varyings")
    }
    p.l.stages[st].outs = outs
    p.outs_set = true
    var xs: [u16; ..64] = []
    xs.push(clip)
    for v in 0..MAX_VARYINGS {
        if (outs >> (v as u32)) & 1 == 1 {
            xs.push(vals[v])
        }
    }
    let r = new_args(p, &xs, t.sp)
    let pt = intern(p, T.Position, t.sp)
    new_expr(p, E.Position(r), pt, span_to(t.sp, close))
}

// The shader's varying named n, of type ty: found, or added.
#[comptime]
fn varying(p: &mut P, n: &Token, ty: u16) -> u32 {
    for v in 0..p.l.varyings.len() {
        if same(&p.l.varyings[v].name, &n.text) {
            if p.l.varyings[v].ty != ty {
                var m = msg("varying ")
                put_name(&mut m, &n.text)
                put(&mut m, " is ")
                put_type(&mut m, &p.l, ty)
                put(&mut m, " here and ")
                put_type(&mut m, &p.l, p.l.varyings[v].ty)
                put(&mut m, " where it is first written; a varying has one type in a shader")
                error_note(n.sp, &m.s, p.l.varyings[v].sp, "it is first written here")
            }
            return v as u32
        }
    }
    if p.l.varyings.len() == MAX_VARYINGS {
        error_at(n.sp, "this shader has more than MAX_VARYINGS = 16 varyings")
    }
    p.l.varyings.push(Varying { name: n.text, ty: ty, sp: n.sp })
    (p.l.varyings.len() - 1) as u32
}

#[comptime]
fn intrinsic(name: &[u8]) -> Option<Intr> {
    if same(name, "dot") { return Some(Intr.Dot) }
    if same(name, "cross") { return Some(Intr.Cross) }
    if same(name, "normalize") { return Some(Intr.Normalize) }
    if same(name, "length") { return Some(Intr.Length) }
    if same(name, "mix") { return Some(Intr.Mix) }
    if same(name, "sin") { return Some(Intr.Sin) }
    if same(name, "cos") { return Some(Intr.Cos) }
    if same(name, "sqrt") { return Some(Intr.Sqrt) }
    if same(name, "abs") { return Some(Intr.Abs) }
    if same(name, "floor") { return Some(Intr.Floor) }
    if same(name, "min") { return Some(Intr.Min) }
    if same(name, "max") { return Some(Intr.Max) }
    if same(name, "clamp") { return Some(Intr.Clamp) }
    if same(name, "sample") { return Some(Intr.Sample) }
    if same(name, "atomic_add") { return Some(Intr.AtomicAdd) }
    if same(name, "barrier") { return Some(Intr.Barrier) }
    if same(name, "subgroup_sum") { return Some(Intr.SubgroupSum) }
    None
}

#[comptime]
fn nargs(t: &Token, xs: &[u16; ..64], n: usize) {
    if xs.len() != n {
        var m = msg("")
        put_name(&mut m, &t.text)
        put(&mut m, " takes ")
        put_num(&mut m, n as u64)
        put(&mut m, if n == 1 { " argument" } else { " arguments" })
        fail(t.sp, &m)
    }
}

// A float scalar or vector, a literal settled to f32.
#[comptime]
fn want_float(p: &mut P, t: &Token, e0: u16, vec_only: bool) -> u16 {
    var e = e0
    if untyped(ty_of(p, e)) {
        let f = ty_scalar(p, Scalar.F32, t.sp)
        e = settle(p, e, f)
    }
    let sh = shape(p, ty_of(p, e))
    if sh.n == 0 || sh.s != Scalar.F32 || (vec_only && sh.n == 1) {
        var m = msg("")
        put_name(&mut m, &t.text)
        put(&mut m, if vec_only { " takes a vector of f32, not " } else { " takes f32 or a vector of f32, not " })
        put_type(&mut m, &p.l, ty_of(p, e))
        fail(sp_of(p, e), &m)
    }
    e
}

// name(args): an intrinsic, simd(...), mat(...); anything else refused.
#[comptime]
fn call_named(p: &mut P, toks: &[Token], t: &Token) -> u16 {
    if is_word(t, "simd") {
        return vector_lit(p, toks, t)
    }
    if is_word(t, "mat") {
        return matrix_lit(p, toks, t)
    }
    let which = intrinsic(&t.text)
    let op = match which {
        Some(o) => o,
        None => {
            if find_local(p, &t.text) != NONE || find_param(p, &t.text) != NONE ||
                find_binding(p, &t.text) != NONE {
                error_at(t.sp, "an indirect call: a lane calls only the intrinsics, by name")
            }
            refuse_name(p, t, true)
        }
    }
    var xs = call_args(p, toks)
    let all = span_to(t.sp, toks[p.pos - 1].sp)
    var rt = NONE
    match op {
        Intr.Dot => {
            nargs(t, &xs, 2)
            xs[0] = want_float(p, t, xs[0], true)
            xs[1] = coerce(p, xs[1], ty_of(p, xs[0]), "dot's second argument")
            rt = ty_scalar(p, Scalar.F32, t.sp)
        }
        Intr.Cross => {
            nargs(t, &xs, 2)
            let v3 = intern(p, T.Vec(Scalar.F32, 3), t.sp)
            xs[0] = coerce(p, xs[0], v3, "cross's argument")
            xs[1] = coerce(p, xs[1], v3, "cross's argument")
            rt = v3
        }
        Intr.Normalize => {
            nargs(t, &xs, 1)
            xs[0] = want_float(p, t, xs[0], true)
            rt = ty_of(p, xs[0])
        }
        Intr.Length => {
            nargs(t, &xs, 1)
            xs[0] = want_float(p, t, xs[0], true)
            rt = ty_scalar(p, Scalar.F32, t.sp)
        }
        Intr.Sin | Intr.Cos | Intr.Sqrt | Intr.Floor => {
            nargs(t, &xs, 1)
            xs[0] = want_float(p, t, xs[0], false)
            rt = ty_of(p, xs[0])
        }
        Intr.Abs => {
            nargs(t, &xs, 1)
            xs[0] = settle_default(p, xs[0])
            let sh = shape(p, ty_of(p, xs[0]))
            if sh.n == 0 || sh.s == Scalar.Bool || sh.s == Scalar.U32 {
                type_error(p, sp_of(p, xs[0]), "abs takes f32, i32, a q<I,F> or a vector of them, not ", ty_of(p, xs[0]), "")
            }
            rt = ty_of(p, xs[0])
        }
        Intr.Mix => {
            nargs(t, &xs, 3)
            if untyped(ty_of(p, xs[0])) && !untyped(ty_of(p, xs[1])) {
                xs[0] = coerce(p, xs[0], ty_of(p, xs[1]), "mix's first argument")
            }
            xs[0] = want_float(p, t, xs[0], false)
            let a = ty_of(p, xs[0])
            xs[1] = coerce(p, xs[1], a, "mix's second argument")
            xs[2] = coerce(p, xs[2], a, "mix's weight")
            rt = a
        }
        Intr.Min | Intr.Max | Intr.Clamp => {
            nargs(t, &xs, if op == Intr.Clamp { 3 } else { 2 })
            var first: usize = 0
            for i in 0..xs.len() {
                if !untyped(ty_of(p, xs[i])) && shape(p, ty_of(p, xs[i])).n > shape(p, ty_of(p, xs[first])).n {
                    first = i
                }
            }
            if untyped(ty_of(p, xs[first])) {
                for i in 0..xs.len() {
                    if !untyped(ty_of(p, xs[i])) {
                        first = i
                    }
                }
            }
            xs[first] = settle_default(p, xs[first])
            let a = ty_of(p, xs[first])
            let sh = shape(p, a)
            if sh.n == 0 || sh.s == Scalar.Bool {
                type_error(p, sp_of(p, xs[first]), "this intrinsic takes numbers or vectors of them, not ", a, "")
            }
            for i in 0..xs.len() {
                xs[i] = coerce(p, xs[i], a, "this argument")
            }
            rt = a
        }
        Intr.Sample => {
            nargs(t, &xs, 3)
            let tb = bind_arg(p, xs[0], BindKind.Texture, "sample's first argument is a texture binding")
            bind_arg(p, xs[1], BindKind.Sampler, "sample's second argument is a sampler binding")
            let v2 = intern(p, T.Vec(Scalar.F32, 2), t.sp)
            xs[2] = coerce(p, xs[2], v2, "sample's coordinate")
            use_texture(p, tb, 1, t.sp)
            rt = intern(p, T.Vec(Scalar.F32, 4), t.sp)
        }
        Intr.AtomicAdd => {
            nargs(t, &xs, 2)
            let root = place_root(p, xs[0])
            if root == NONE || p.l.bindings[root as usize].kind != BindKind.Storage {
                error_at(sp_of(p, xs[0]), "atomic_add's first argument is an element, or a field of one, of a storage buffer")
            }
            if !p.l.bindings[root as usize].writable {
                var m = msg("binding ")
                put_name(&mut m, &p.l.bindings[root as usize].name)
                put(&mut m, " is read-only in a lane (&[T]): atomic_add writes it")
                fail(sp_of(p, xs[0]), &m)
            }
            let a = ty_of(p, xs[0])
            let sh = shape(p, a)
            if sh.n != 1 || !is_intg(sh.s) {
                type_error(p, sp_of(p, xs[0]), "atomic_add adds to an i32 or a u32, not ", a, "")
            }
            xs[1] = coerce(p, xs[1], a, "the value added")
            rt = a
        }
        Intr.Barrier => {
            nargs(t, &xs, 0)
            if p.kind != StageKind.Compute {
                error_at(t.sp, "barrier is a compute stage's")
            }
            if p.depth != 0 {
                error_at(t.sp, "barrier is at the top of a compute stage's body, where every invocation reaches it")
            }
            rt = intern(p, T.Void, t.sp)
        }
        Intr.SubgroupSum => {
            nargs(t, &xs, 1)
            if p.kind != StageKind.Compute {
                error_at(t.sp, "subgroup_sum is a compute stage's")
            }
            xs[0] = settle_default(p, xs[0])
            let sh = shape(p, ty_of(p, xs[0]))
            if sh.n != 1 || !(sh.s == Scalar.F32 || is_intg(sh.s)) {
                type_error(p, sp_of(p, xs[0]), "subgroup_sum adds f32, i32 or u32, not ", ty_of(p, xs[0]), "")
            }
            rt = ty_of(p, xs[0])
        }
        _ => {}
    }
    let r = new_args(p, &xs, t.sp)
    new_expr(p, E.Call(op, r), rt, all)
}

#[comptime]
fn bind_arg(p: &mut P, e: u16, kind: BindKind, what: &[u8]) -> u16 {
    match p.l.exprs[e as usize].e {
        E.Bind(k) => {
            if p.l.bindings[k as usize].kind == kind {
                return k as u16
            }
        }
        _ => {}
    }
    error_at(sp_of(p, e), what)
}

// simd(a, b, ...): the lanes of its arguments, 2 to 4 in all.
#[comptime]
fn vector_lit(p: &mut P, toks: &[Token], t: &Token) -> u16 {
    var xs = call_args(p, toks)
    let all = span_to(t.sp, toks[p.pos - 1].sp)
    var s = Scalar.I32
    var have = false
    var any_float = false
    for x in &xs {
        let xt = ty_of(p, x)
        if xt == UNTYPED_FLOAT {
            any_float = true
        }
        if !untyped(xt) && !have {
            let sh = shape(p, xt)
            if sh.n == 0 || sh.s == Scalar.Bool {
                type_error(p, sp_of(p, x), "simd's lanes are numbers or vectors of them, not ", xt, "")
            }
            s = sh.s
            have = true
        }
    }
    if !have {
        // literals only: the lanes the context wants, else f32 or i32
        let hs = shape(p, p.hint)
        if p.hint != NONE && hs.n > 0 && is_numeric(hs.s) && !(is_intg(hs.s) && any_float) {
            s = hs.s
        } else {
            s = if any_float { Scalar.F32 } else { Scalar.I32 }
        }
    }
    let st = ty_scalar(p, s, t.sp)
    var lanes: u32 = 0
    for i in 0..xs.len() {
        xs[i] = settle(p, xs[i], st)
        let sh = shape(p, ty_of(p, xs[i]))
        if !same_scalar(sh.s, s) || sh.n == 0 {
            var m = msg("simd's arguments are lanes of one type: ")
            put_type(&mut m, &p.l, st)
            put(&mut m, ", not ")
            put_type(&mut m, &p.l, ty_of(p, xs[i]))
            fail(sp_of(p, xs[i]), &m)
        }
        lanes += sh.n as u32
    }
    if lanes < 2 || lanes > 4 {
        error_at(t.sp, "a vector has 2 to 4 lanes")
    }
    let vt = intern(p, T.Vec(s, lanes as u8), t.sp)
    let r = new_args(p, &xs, t.sp)
    new_expr(p, E.Construct(r), vt, all)
}

// mat(c0, c1, ...): a matrix of 2 to 4 columns, simd<f32, M> each.
#[comptime]
fn matrix_lit(p: &mut P, toks: &[Token], t: &Token) -> u16 {
    let xs = call_args(p, toks)
    let all = span_to(t.sp, toks[p.pos - 1].sp)
    if xs.len() < 2 || xs.len() > 4 {
        error_at(t.sp, "a matrix has 2 to 4 columns: mat(c0, c1, …)")
    }
    let ct = ty_of(p, xs[0])
    let m = match t_of(p, ct) {
        T.Vec(s, m) => {
            if s != Scalar.F32 {
                type_error(p, sp_of(p, xs[0]), "a matrix's columns are simd<f32, M>, not ", ct, "")
            }
            m
        }
        _ => type_error(p, sp_of(p, xs[0]), "a matrix's columns are simd<f32, M>, not ", ct, ""),
    }
    for x in &xs {
        if ty_of(p, x) != ct {
            type_error(p, sp_of(p, x), "every column of a matrix has one type; this one is ", ty_of(p, x), "")
        }
    }
    let mt = intern(p, T.Mat(xs.len() as u8, m), t.sp)
    let r = new_args(p, &xs, t.sp)
    new_expr(p, E.Construct(r), mt, all)
}

// The binding a place is an element (or a field of one) of, else NONE.
#[comptime]
fn place_root(p: &P, e: u16) -> u16 {
    var x = e
    loop {
        match p.l.exprs[x as usize].e {
            E.Field(b, _) => { x = b }
            E.Swizzle(b, _, _) => { x = b }
            E.Index(b, _) => { x = b }
            E.Bind(k) => return k as u16,
            _ => return NONE,
        }
    }
}

// A place a statement writes: a var, a field or lanes of one, an element
// of a local array or of a writable storage buffer (docs/shader.md §7.3).
#[comptime]
fn check_place(p: &P, e: u16) {
    let x = p.l.exprs[e as usize]
    match x.e {
        E.Local(k) => {
            if !p.l.locals[k as usize].mutable {
                var m = msg("")
                put_name(&mut m, &p.l.locals[k as usize].name)
                put(&mut m, " is a let: declare it with var to change it")
                fail(x.sp, &m)
            }
        }
        E.Field(b, _) => check_place(p, b),
        E.Swizzle(b, n, sel) => {
            for i in 0..n {
                for j in 0..i {
                    if ((sel >> (2 * i)) & 3) == ((sel >> (2 * j)) & 3) {
                        error_at(x.sp, "a swizzle written to names each lane once")
                    }
                }
            }
            check_place(p, b)
        }
        E.Index(b, _) => {
            match p.l.exprs[b as usize].e {
                E.Bind(k) => {
                    let bd = p.l.bindings[k as usize]
                    if bd.kind != BindKind.Storage || !bd.writable {
                        var m = msg("binding ")
                        put_name(&mut m, &bd.name)
                        put(&mut m, " is read-only in a lane (")
                        put(&mut m, if bd.kind == BindKind.Storage { "&[T]" } else { "a uniform" })
                        put(&mut m, ")")
                        fail(x.sp, &m)
                    }
                }
                _ => check_place(p, b),
            }
        }
        E.Bind(k) => {
            var m = msg("binding ")
            put_name(&mut m, &p.l.bindings[k as usize].name)
            put(&mut m, " is read-only in a lane (")
            put(&mut m, if p.l.bindings[k as usize].kind == BindKind.Push { "push constants" } else { "a uniform" })
            put(&mut m, ")")
            fail(x.sp, &m)
        }
        E.Param(k) => {
            var m = msg("")
            put_name(&mut m, &p.l.params[k as usize].name)
            put(&mut m, " is a stage input: it cannot be written")
            fail(x.sp, &m)
        }
        _ => error_at(x.sp, "this is not a place a lane can write: a var, a field or element of one, or an element of a storage buffer"),
    }
}

// ---- statements ---------------------------------------------------------------------

// { statements }: a block of its own scope.
#[comptime]
fn parse_block(p: &mut P, toks: &[Token]) -> Block {
    skip_nl(p, toks)
    let open = expect(p, toks, "{", "'{'")
    open_nest(p, open)
    let mark = p.scope.len()
    p.depth += 1
    var ks: [u16; ..128] = []
    loop {
        skip_semis(p, toks)
        if at_punct(p, toks, "}") {
            break
        }
        if toks[p.pos].kind == Kind.End {
            error_at(open, "'{' is never closed")
        }
        if ks.len() == MAX_BLOCK {
            error_at(toks[p.pos].sp, "a block has at most 128 statements")
        }
        ks.push(statement(p, toks, false))
    }
    p.pos += 1
    p.depth -= 1
    p.nest -= 1
    while p.scope.len() > mark {
        p.scope.pop()
    }
    kids(p, &ks, open)
}

#[comptime]
fn kids(p: &mut P, ks: &[u16; ..128], sp: Span) -> Block {
    if p.l.kids.len() + ks.len() > MAX_STMTS {
        error_at(sp, "this shader has more than MAX_STMTS = 512 statements")
    }
    let first = p.l.kids.len() as u16
    for k in ks {
        p.l.kids.push(k)
    }
    Block { first: first, len: ks.len() as u16 }
}

#[comptime]
fn skip_semis(p: &mut P, toks: &[Token]) {
    while toks[p.pos].kind == Kind.Newline || is_punct(&toks[p.pos], ";") {
        p.pos += 1
    }
}

// The end of a statement: a line break, ';', '}' or the stage's end.
#[comptime]
fn end_stmt(p: &mut P, toks: &[Token]) {
    let t = toks[p.pos]
    if t.kind == Kind.Newline || t.kind == Kind.End || is_punct(&t, ";") || is_punct(&t, "}") ||
        is_punct(&t, ",") {
        return
    }
    expected(&t, "the end of the statement")
}

// The stage's body: statements to its End, a final expression its result.
#[comptime]
fn stage_body(p: &mut P, toks: &[Token]) {
    var ks: [u16; ..128] = []
    let st = p.stage
    loop {
        skip_semis(p, toks)
        if toks[p.pos].kind == Kind.End {
            break
        }
        if is_punct(&toks[p.pos], "}") {
            expected(&toks[p.pos], "a statement")
        }
        if ks.len() == MAX_BLOCK {
            error_at(toks[p.pos].sp, "a block has at most 128 statements")
        }
        ks.push(statement(p, toks, true))
    }
    let b = kids(p, &ks, p.l.stages[st].sp)
    p.l.stages[st].body = b
    if p.kind != StageKind.Compute && !returns(p, b) {
        error_at(toks[p.end].sp, if p.kind == StageKind.Vertex { "a vertex stage returns Position on every path; this one can end without a value" } else { "a fragment stage returns simd<f32, 4> on every path; this one can end without a value" })
    }
}

// Does every path through b end in a return?
#[comptime]
fn returns(p: &P, b: Block) -> bool {
    if b.len == 0 {
        return false
    }
    let s = p.l.stmts[p.l.kids[(b.first + b.len - 1) as usize] as usize]
    match s.s {
        S.Return(_) => true,
        S.If(_, t, e) => e.len > 0 && returns(p, t) && returns(p, e),
        S.Match(_, arms) => {
            for i in 0..arms.len {
                if !returns(p, p.l.arms[(arms.first + i) as usize].body) {
                    return false
                }
            }
            true
        }
        _ => false,
    }
}

#[comptime]
fn assign_op(t: &Token) -> Option<Bin> {
    if t.kind != Kind.Punct {
        return None
    }
    if same(&t.text, "+=") { return Some(Bin.Add) }
    if same(&t.text, "-=") { return Some(Bin.Sub) }
    if same(&t.text, "*=") { return Some(Bin.Mul) }
    if same(&t.text, "/=") { return Some(Bin.Div) }
    if same(&t.text, "%=") { return Some(Bin.Rem) }
    if same(&t.text, "&=") { return Some(Bin.And) }
    if same(&t.text, "|=") { return Some(Bin.Or) }
    if same(&t.text, "^=") { return Some(Bin.Xor) }
    if same(&t.text, "<<=") { return Some(Bin.Shl) }
    if same(&t.text, ">>=") { return Some(Bin.Shr) }
    None
}

// The stage's result type, or NONE (compute).
#[comptime]
fn result_ty(p: &P) -> u16 {
    if p.kind == StageKind.Compute { NONE } else { p.l.stages[p.stage].result }
}

#[comptime]
fn statement(p: &mut P, toks: &[Token], top: bool) -> u16 {
    let t = toks[p.pos]
    if is_keyword(&t, "let") || is_keyword(&t, "var") {
        p.pos += 1
        let n = toks[p.pos]
        if n.kind != Kind.Ident {
            expected(&n, "a name after let or var")
        }
        p.pos += 1
        var ty = NONE
        if at_punct(p, toks, ":") {
            p.pos += 1
            ty = parse_type(p, toks)
        }
        expect(p, toks, "=", "'=' and the value")
        skip_nl(p, toks)
        var e = parse_hinted(p, toks, ty)
        if ty != NONE {
            e = coerce(p, e, ty, "this value")
        } else {
            e = settle_default(p, e)
            ty = ty_of(p, e)
            match t_of(p, ty) {
                T.Void => error_at(sp_of(p, e), "this has no value to keep"),
                T.Position => error_at(sp_of(p, e), "a Position is the vertex stage's result: return it"),
                T.Array(_, n) => {
                    if n == 0 {
                        error_at(sp_of(p, e), "a storage buffer is reached by its elements, not kept whole")
                    }
                }
                T.Texture(_) => error_at(sp_of(p, e), "a texture is used through sample(), read() and write()"),
                T.Sampler => error_at(sp_of(p, e), "a sampler is used through sample()"),
                _ => {}
            }
        }
        end_stmt(p, toks)
        let k = declare(p, &n, ty, is_keyword(&t, "var"))
        return new_stmt(p, S.Let(k, e), span_to(t.sp, sp_of(p, e)))
    }
    if is_keyword(&t, "if") {
        return if_stmt(p, toks)
    }
    if is_keyword(&t, "for") {
        return for_stmt(p, toks)
    }
    if is_keyword(&t, "match") {
        return match_stmt(p, toks)
    }
    if is_keyword(&t, "while") || is_keyword(&t, "loop") {
        var m = msg("a lane has no unbounded loops: ")
        put_name(&mut m, &t.text)
        put(&mut m, " may never end; write a bounded for i in a..b")
        fail(t.sp, &m)
    }
    if is_keyword(&t, "return") {
        p.pos += 1
        let nt = toks[p.pos]
        let rt = result_ty(p)
        let bare = nt.kind == Kind.Newline || nt.kind == Kind.End || is_punct(&nt, ";") || is_punct(&nt, "}")
        if bare {
            if rt != NONE {
                type_error(p, t.sp, "this stage returns ", rt, ": return a value")
            }
            return new_stmt(p, S.Return(NONE), t.sp)
        }
        var ahead = p.pos
        while toks[ahead].kind != Kind.Newline && toks[ahead].kind != Kind.End &&
            !is_punct(&toks[ahead], ";") && !is_punct(&toks[ahead], "}") {
            if is_keyword(&toks[ahead], "from") {
                error_at(toks[ahead].sp, "a lane has no 'return ... from': it returns from its stage only")
            }
            ahead += 1
        }
        if rt == NONE {
            error_at(nt.sp, "a compute stage returns nothing: 'return' ends the invocation")
        }
        if is_keyword(&nt, "from") {
            error_at(nt.sp, "a lane has no 'return ... from': it returns from its stage only")
        }
        var e = parse_hinted(p, toks, rt)
        if at_keyword(p, toks, "from") {
            error_at(toks[p.pos].sp, "a lane has no 'return ... from': it returns from its stage only")
        }
        e = coerce(p, e, rt, "this stage's result")
        end_stmt(p, toks)
        return new_stmt(p, S.Return(e), span_to(t.sp, sp_of(p, e)))
    }
    if is_keyword(&t, "break") || is_keyword(&t, "continue") {
        p.pos += 1
        if p.loops == 0 {
            var m = msg("")
            put_name(&mut m, &t.text)
            put(&mut m, " is inside a for")
            fail(t.sp, &m)
        }
        end_stmt(p, toks)
        return new_stmt(p, if is_keyword(&t, "break") { S.Break } else { S.Continue }, t.sp)
    }
    if is_keyword(&t, "const") || is_keyword(&t, "static") || is_keyword(&t, "fn") {
        var m = msg("a lane declares let and var only, not ")
        put_name(&mut m, &t.text)
        fail(t.sp, &m)
    }
    // an expression: an assignment, a call, or the stage's final value
    let e = parse_hinted(p, toks, if top { result_ty(p) } else { NONE })
    let nt = toks[p.pos]
    if is_punct(&nt, "=") {
        p.pos += 1
        skip_nl(p, toks)
        check_place(p, e)
        var v = parse_hinted(p, toks, ty_of(p, e))
        v = coerce(p, v, ty_of(p, e), "the value assigned")
        end_stmt(p, toks)
        return new_stmt(p, S.Assign(e, v), span_to(sp_of(p, e), sp_of(p, v)))
    }
    match assign_op(&nt) {
        Some(op) => {
            p.pos += 1
            skip_nl(p, toks)
            check_place(p, e)
            let v0 = parse_hinted(p, toks, ty_of(p, e))
            // typed as e op v would be, and the same type as e
            let probe = binary(p, op, e, v0, nt.sp)
            if ty_of(p, probe) != ty_of(p, e) {
                type_error(p, nt.sp, "this compound assignment gives ", ty_of(p, probe), " to a place of another type")
            }
            let v = match p.l.exprs[probe as usize].e {
                E.Binary(_, _, b) => b,
                _ => v0,
            }
            p.l.exprs.pop()   // the probe is not kept; its operands are
            end_stmt(p, toks)
            return new_stmt(p, S.AssignOp(op, e, v), span_to(sp_of(p, e), sp_of(p, v)))
        }
        None => {}
    }
    end_stmt(p, toks)
    let et = ty_of(p, e)
    let void = !untyped(et) && match t_of(p, et) { T.Void => true, _ => false }
    let is_call = match p.l.exprs[e as usize].e { E.Call(_, _) => true, _ => false }
    // the stage's final value: the last statement of its body (a call of
    // an intrinsic with a value too, `{ sample(t, s, uv) }`)
    var after = p.pos
    while toks[after].kind == Kind.Newline || is_punct(&toks[after], ";") {
        after += 1
    }
    let last = top && toks[after].kind == Kind.End && result_ty(p) != NONE
    if void || (is_call && !last) {
        return new_stmt(p, S.Eval(e), sp_of(p, e))
    }
    if last {
        let v = coerce(p, e, result_ty(p), "this stage's result")
        return new_stmt(p, S.Return(v), sp_of(p, v))
    }
    error_at(sp_of(p, e), "this value is not used: a lane's statement assigns, calls an intrinsic or returns")
}

#[comptime]
fn cond(p: &mut P, toks: &[Token]) -> u16 {
    let c = parse_hinted(p, toks, NONE)
    let ct = ty_of(p, c)
    if untyped(ct) || shape(p, ct).n != 1 || shape(p, ct).s != Scalar.Bool {
        type_error(p, sp_of(p, c), "an if takes a bool, not ", ct, ": compare it, as in x != 0")
    }
    c
}

#[comptime]
fn if_stmt(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    p.pos += 1
    let c = cond(p, toks)
    let then = parse_block(p, toks)
    var els = Block { first: 0, len: 0 }
    var save = p.pos
    while toks[save].kind == Kind.Newline {
        save += 1
    }
    if is_keyword(&toks[save], "else") {
        p.pos = save + 1
        if at_keyword(p, toks, "if") {
            p.depth += 1
            let inner = if_stmt(p, toks)
            p.depth -= 1
            var one: [u16; ..128] = []
            one.push(inner)
            els = kids(p, &one, t.sp)
        } else {
            els = parse_block(p, toks)
        }
    }
    new_stmt(p, S.If(c, then, els), t.sp)
}

#[comptime]
fn for_stmt(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    p.pos += 1
    let n = toks[p.pos]
    if n.kind != Kind.Ident {
        expected(&n, "the counter's name after for")
    }
    p.pos += 1
    if !at_keyword(p, toks, "in") {
        expected(&toks[p.pos], "'in'")
    }
    p.pos += 1
    let saved = p.hint
    p.hint = NONE
    var a = parse_add(p, toks)
    if !at_punct(p, toks, "..") {
        error_at(sp_of(p, a), "a lane's for runs over a range a..b of integers")
    }
    p.pos += 1
    var b = parse_add(p, toks)
    p.hint = saved
    if untyped(ty_of(p, a)) && !untyped(ty_of(p, b)) {
        a = coerce(p, a, ty_of(p, b), "the range's start")
    }
    a = settle_default(p, a)
    b = coerce(p, b, ty_of(p, a), "the range's end")
    let sh = shape(p, ty_of(p, a))
    if sh.n != 1 || !is_intg(sh.s) {
        type_error(p, sp_of(p, a), "a lane's for counts in i32 or u32, not ", ty_of(p, a), "")
    }
    let mark = p.scope.len()
    let k = declare(p, &n, ty_of(p, a), false)
    p.loops += 1
    let body = parse_block(p, toks)
    p.loops -= 1
    while p.scope.len() > mark {
        p.scope.pop()
    }
    new_stmt(p, S.For(k, a, b, body), t.sp)
}

#[comptime]
fn match_stmt(p: &mut P, toks: &[Token]) -> u16 {
    let t = toks[p.pos]
    p.pos += 1
    var e = parse_hinted(p, toks, NONE)
    e = settle_default(p, e)
    let et = ty_of(p, e)
    let sh = shape(p, et)
    if sh.n != 1 || !(is_intg(sh.s) || sh.s == Scalar.Bool) {
        type_error(p, sp_of(p, e), "a lane's match takes i32, u32 or bool, not ", et, "")
    }
    skip_nl(p, toks)
    let open = expect(p, toks, "{", "'{'")
    open_nest(p, open)
    var has_default = false
    var tmp: [Arm; ..MAX_ARMS] = []
    var seen: [u64; ..MAX_PATS] = []
    skip_semis(p, toks)
    while !at_punct(p, toks, "}") {
        let a = toks[p.pos]
        if has_default {
            error_at(a.sp, "the '_' arm is the last")
        }
        let pfirst = p.l.pats.len() as u16
        var npats: u16 = 0
        var dflt = false
        loop {
            let pt = toks[p.pos]
            if is_word(&pt, "_") || (pt.kind == Kind.Ident && same(&pt.text, "_")) {
                p.pos += 1
                dflt = true
            } else {
                let lit = parse_unary(p, toks)
                let v = match p.l.exprs[lit as usize].e {
                    E.Lit(k) => {
                        if !untyped(ty_of(p, lit)) && ty_of(p, lit) != et {
                            type_error(p, pt.sp, "this pattern is ", ty_of(p, lit), " and the match's value is not")
                        }
                        settle(p, lit, et)
                        p.l.lits[k as usize].bits
                    }
                    _ => error_at(pt.sp, "a lane's match arm is integer literals joined by '|', or '_'"),
                }
                for w in &seen {
                    if w == v {
                        error_at(pt.sp, "this value is matched by an earlier arm")
                    }
                }
                seen.push(v)
                if p.l.pats.len() == MAX_PATS {
                    error_at(pt.sp, "this shader has more than MAX_PATS = 128 match patterns")
                }
                p.l.pats.push(v)
                npats += 1
            }
            if !at_punct(p, toks, "|") {
                break
            }
            p.pos += 1
        }
        expect(p, toks, "=>", "'=>'")
        skip_nl(p, toks)
        var body = Block { first: 0, len: 0 }
        if at_punct(p, toks, "{") {
            body = parse_block(p, toks)
        } else {
            p.depth += 1
            let s = statement(p, toks, false)
            p.depth -= 1
            var one: [u16; ..128] = []
            one.push(s)
            body = kids(p, &one, a.sp)
        }
        if dflt {
            has_default = true
        }
        if tmp.len() == MAX_ARMS {
            error_at(a.sp, "this shader has more than MAX_ARMS = 64 match arms")
        }
        tmp.push(Arm { pats: Range { first: pfirst, len: npats }, default: dflt, body: body, sp: a.sp })
        skip_semis(p, toks)
        if at_punct(p, toks, ",") {
            p.pos += 1
        }
        skip_semis(p, toks)
    }
    let close = expect(p, toks, "}", "'}'")
    p.nest -= 1
    let bool_all = sh.s == Scalar.Bool && seen.len() == 2
    if !has_default && !bool_all {
        error_at(close, "a lane's match covers every value: end it with a '_' arm")
    }
    if p.l.arms.len() + tmp.len() > MAX_ARMS {
        error_at(t.sp, "this shader has more than MAX_ARMS = 64 match arms")
    }
    // the arms of a match inside an arm were pushed first: this one's
    // follow them, contiguous
    let first = p.l.arms.len() as u16
    for a in &tmp {
        p.l.arms.push(a)
    }
    new_stmt(p, S.Match(e, Range { first: first, len: tmp.len() as u16 }), t.sp)
}

// ---- after the stages ---------------------------------------------------------------

#[comptime]
fn finish(p: &mut P) {
    // a fragment varying's location: its varying's index
    for s in 0..p.l.stages.len() {
        if p.l.stages[s].kind != StageKind.Fragment {
            continue
        }
        let r = p.l.stages[s].params
        for i in 0..r.len {
            let k = (r.first + i) as usize
            if p.l.params[k].builtin != Builtin.Varying {
                continue
            }
            let name = p.l.params[k].name
            var loc = NONE
            for v in 0..p.l.varyings.len() {
                if same(&p.l.varyings[v].name, &name) {
                    loc = v as u16
                }
            }
            if loc == NONE {
                if p.l.varyings.len() == MAX_VARYINGS {
                    error_at(p.l.params[k].sp, "this shader has more than MAX_VARYINGS = 16 varyings")
                }
                p.l.varyings.push(Varying { name: name, ty: p.l.params[k].ty, sp: p.l.params[k].sp })
                loc = (p.l.varyings.len() - 1) as u16
            }
            p.l.params[k].location = loc as u8
        }
    }
    // what each stage reads and writes
    for s in 0..p.l.stages.len() {
        let b = p.l.stages[s].body
        var rw = RW { reads: 0, writes: 0 }
        walk_block(p, b, &mut rw)
        p.l.stages[s].reads = rw.reads
        p.l.stages[s].writes = rw.writes
    }
}

struct RW {
    reads: u32,
    writes: u32,
}

#[comptime]
fn walk_block(p: &P, b: Block, rw: &mut RW) {
    for i in 0..b.len {
        let s = p.l.stmts[p.l.kids[(b.first + i) as usize] as usize]
        match s.s {
            S.Let(_, e) => walk(p, e, rw, false),
            S.Assign(pl, e) => {
                walk(p, pl, rw, true)
                walk(p, e, rw, false)
            }
            S.AssignOp(_, pl, e) => {
                walk(p, pl, rw, true)
                walk(p, pl, rw, false)
                walk(p, e, rw, false)
            }
            S.Eval(e) => walk(p, e, rw, false),
            S.If(c, t, e) => {
                walk(p, c, rw, false)
                walk_block(p, t, rw)
                walk_block(p, e, rw)
            }
            S.For(_, a, z, body) => {
                walk(p, a, rw, false)
                walk(p, z, rw, false)
                walk_block(p, body, rw)
            }
            S.Match(e, arms) => {
                walk(p, e, rw, false)
                for j in 0..arms.len {
                    walk_block(p, p.l.arms[(arms.first + j) as usize].body, rw)
                }
            }
            S.Return(e) => {
                if e != NONE {
                    walk(p, e, rw, false)
                }
            }
            _ => {}
        }
    }
}

// The bindings expression e reads (store: e is a place being written:
// its root binding is written, its indices read).
#[comptime]
fn walk(p: &P, e: u16, rw: &mut RW, store: bool) {
    match p.l.exprs[e as usize].e {
        E.Bind(k) => {
            if store {
                rw.writes = rw.writes | (1 << k as u32)
            } else {
                rw.reads = rw.reads | (1 << k as u32)
            }
        }
        E.Len(k) => { rw.reads = rw.reads | (1 << k as u32) }
        E.Field(b, _) => walk(p, b, rw, store),
        E.Swizzle(b, _, _) => walk(p, b, rw, store),
        E.Index(b, i) => {
            walk(p, b, rw, store)
            walk(p, i, rw, false)
        }
        E.Unary(_, a) => walk(p, a, rw, false),
        E.Binary(_, a, b) => {
            walk(p, a, rw, false)
            walk(p, b, rw, false)
        }
        E.Convert(a) => walk(p, a, rw, false),
        E.Splat(a) => walk(p, a, rw, false),
        E.Construct(r) => walk_args(p, r, rw),
        E.Position(r) => walk_args(p, r, rw),
        E.Call(op, r) => {
            if op == Intr.AtomicAdd {
                walk(p, p.l.args[r.first as usize], rw, true)
            }
            if op == Intr.Write {
                walk(p, p.l.args[r.first as usize], rw, true)
                for j in 1..r.len {
                    walk(p, p.l.args[(r.first + j) as usize], rw, false)
                }
            } else {
                walk_args(p, r, rw)
            }
        }
        _ => {}
    }
}

#[comptime]
fn walk_args(p: &P, r: Range, rw: &mut RW) {
    for j in 0..r.len {
        walk(p, p.l.args[(r.first + j) as usize], rw, false)
    }
}
