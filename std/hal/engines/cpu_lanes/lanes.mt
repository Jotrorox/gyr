// hal.engines.cpu_lanes: the engine every target has for a shader's
// compute stages (docs/shader.md §12, §13). lower() turns the lane AST
// into Mote source: per compute stage a kernel that runs the stage over
// the dispatch range LANES invocations at a time, every value that differs
// between invocations a simd<T, LANES> (a vector one per lane of it, a
// struct one per field), if-converted under a mask of the lanes that run;
// and the handle's functions (load, a bind per binding, readback). The
// compiler compiles that source as part of the shader's module (§13), so
// the kernel is a real function of the image, which mote size counts.
// Graphics stages and textures need a GPU: refused at their use.

use std.shader.{Header, Lanes, T, Type, Scalar, E, S, Bin, Un, Intr, Expr, Block, Range, Span, BindKind, StageKind, Builtin, Msg, msg, put, put_num, put_name, fail, error_at, NONE}

pub const LANES: u32 = 4   // invocations a pass of a kernel runs: a 128-bit register of f32

// The generated source; the compiler compiles it as a file of the
// shader's module (docs/shader.md §13).
pub struct Image {
    pub source: [u8; ..262144],     // MAX_SOURCE
}

// A handle's method the engine is asked about (docs/shader.md §11).
pub struct Call {
    pub method: [u8; ..16],
    pub sp: Span,
}

// What the CPU engine cannot do at a handle's call: draw.
#[comptime]
pub fn check_call(h: &Header, l: &Lanes, call: &Call) {
    if call.method == "draw" {
        error_at(call.sp, "engine 'cpu_lanes' runs compute stages only: draw needs a GPU engine (a host whose CAPS.gpu is true, docs/shader.md §12.6)")
    }
}

// ---- the generator's state ---------------------------------------------------

struct G {
    o: [u8; ..262144],
    sp: Span,                  // the shader's, where a limit crossed is reported
    ind: u32,
    tmp: u32,
    name: [u8; ..40],          // the shader's: every generated item is name__…
    uni: [bool; ..64],         // a local holds the same value in every lane
    div: u32,                  // > 0: not every lane of the pass may run here
    lp: u32,                   // the innermost for's number (0: none)
    loops: u32,
    stage: usize,
    changed: bool,             // analyze: a local turned varying this round
    dyn_e: u16,                // place_comps: the expression of a non-constant index (NONE)
    dyn_n: u32,                // its elements' components
}

// A value: components named PRE ID _ (FIRST + c), uniform or one simd each.
struct V {
    pre: u8,
    id: u32,
    first: u32,
    n: u32,
    uni: bool,
    ty: u16,
}

// One byte of the source; a source past MAX_SOURCE is an error at the
// shader naming the limit (a capped array's push past its cap is dropped).
#[comptime]
fn wc(g: &mut G, c: u8) {
    if g.o.push(c).is_none() {
        fail(g.sp, &msg("engine 'cpu_lanes': the shader's generated source is over MAX_SOURCE = 262144 bytes (docs/shader.md §13)"))
    }
}

#[comptime]
fn w(g: &mut G, s: &[u8]) {
    for c in s {
        wc(g, c)
    }
}

#[comptime]
fn wd(g: &mut G, v: u64) {
    var d: [u8; ..20] = []
    var x = v
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var i = d.len()
    while i > 0 {
        i -= 1
        wc(g, d[i])
    }
}

// v as a signed number of `bits` bits.
#[comptime]
fn wsigned(g: &mut G, v: u64, bits: u32) {
    if (v >> (bits - 1) as u64) & 1 == 1 {
        let mag = (1 << bits as u64) - v
        if bits == 32 && mag == 0x8000_0000 {
            w(g, "(0 - 2147483647 - 1)")
            return
        }
        w(g, "(0 - ")
        wd(g, mag)
        w(g, ")")
        return
    }
    wd(g, v)
}

#[comptime]
fn nl(g: &mut G) {
    w(g, "\n")
    for _ in 0..g.ind {
        w(g, "    ")
    }
}

// name__ (the shader's prefix)
#[comptime]
fn wp(g: &mut G) {
    let n = g.name
    w(g, &n)
    w(g, "__")
}

#[comptime]
fn new_tmp(g: &mut G) -> u32 {
    g.tmp += 1
    g.tmp
}

#[comptime]
fn wcomp(g: &mut G, v: V, c: u32) {
    wc(g, v.pre)
    wd(g, v.id as u64)
    w(g, "_")
    wd(g, (v.first + c) as u64)
}

// ---- types: components -------------------------------------------------------

#[comptime]
fn ncomp(l: &Lanes, ty: u16) -> u32 {
    match l.types[ty as usize].t {
        T.Scalar(_) => 1,
        T.Vec(_, n) => n as u32,
        T.Mat(n, m) => (n as u32) * (m as u32),
        T.Array(e, n) => n * ncomp(l, e),
        T.Struct(k) => {
            let s = l.structs[k as usize]
            var c: u32 = 0
            for i in 0..s.fields.len {
                c += ncomp(l, l.fields[(s.fields.first + i) as usize].ty)
            }
            c
        }
        _ => 0,
    }
}

// The scalar of component c of a value of type ty.
#[comptime]
fn csc(l: &Lanes, ty: u16, c: u32) -> Scalar {
    match l.types[ty as usize].t {
        T.Scalar(s) => s,
        T.Vec(s, _) => s,
        T.Mat(_, _) => Scalar.F32,
        T.Array(e, _) => csc(l, e, c % ncomp(l, e)),
        T.Struct(k) => {
            let s = l.structs[k as usize]
            var at: u32 = 0
            for i in 0..s.fields.len {
                let f = l.fields[(s.fields.first + i) as usize]
                let n = ncomp(l, f.ty)
                if c < at + n {
                    return csc(l, f.ty, c - at)
                }
                at += n
            }
            Scalar.F32
        }
        _ => Scalar.F32,
    }
}

// Where component c of a Mote value of type ty is: a path from the value
// (".pos", "[2]") and the lane of a simd there (-1: none).
struct Path {
    p: [u8; ..96],
    lane: i32,
}

#[comptime]
fn cpath(l: &Lanes, ty: u16, c: u32, out: &mut Path) {
    match l.types[ty as usize].t {
        T.Scalar(_) => {}
        T.Vec(_, _) => { out.lane = c as i32 }
        T.Mat(_, m) => {
            ppush(out, "[")
            pnum(out, (c / (m as u32)) as u64)
            ppush(out, "]")
            out.lane = (c % (m as u32)) as i32
        }
        T.Array(e, _) => {
            let n = ncomp(l, e)
            ppush(out, "[")
            pnum(out, (c / n) as u64)
            ppush(out, "]")
            cpath(l, e, c % n, out)
        }
        T.Struct(k) => {
            let s = l.structs[k as usize]
            var at: u32 = 0
            for i in 0..s.fields.len {
                let f = l.fields[(s.fields.first + i) as usize]
                let n = ncomp(l, f.ty)
                if c < at + n {
                    ppush(out, ".")
                    ppush(out, &f.name)
                    cpath(l, f.ty, c - at, out)
                    return
                }
                at += n
            }
        }
        _ => {}
    }
}

#[comptime]
fn ppush(p: &mut Path, s: &[u8]) {
    for c in s {
        p.p.push(c)
    }
}

#[comptime]
fn pnum(p: &mut Path, v: u64) {
    var d: [u8; ..20] = []
    var x = v
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var i = d.len()
    while i > 0 {
        i -= 1
        p.p.push(d[i])
    }
}

// The first component of field f of a struct value.
#[comptime]
fn field_at(l: &Lanes, sty: u16, f: u16) -> u32 {
    match l.types[sty as usize].t {
        T.Struct(k) => {
            let s = l.structs[k as usize]
            var at: u32 = 0
            for i in 0..s.fields.len {
                if s.fields.first + i == f {
                    return at
                }
                at += ncomp(l, l.fields[(s.fields.first + i) as usize].ty)
            }
            at
        }
        _ => 0,
    }
}

#[comptime]
fn qbits(s: Scalar) -> u32 {
    match s {
        Scalar.Q(i, f) => (i as u32) + (f as u32),
        _ => 32,
    }
}

#[comptime]
fn qfrac(s: Scalar) -> u32 {
    match s {
        Scalar.Q(_, f) => f as u32,
        _ => 0,
    }
}

#[comptime]
fn is_q(s: Scalar) -> bool {
    match s {
        Scalar.Q(_, _) => true,
        _ => false,
    }
}

// The Mote type of a component: a scalar where it is uniform, a simd of
// the lanes where it varies (a q's raw value in i32; a bool a mask's bits).
#[comptime]
fn wtype(g: &mut G, s: Scalar, uni: bool) {
    if uni {
        w(g, match s {
            Scalar.Bool => "bool",
            Scalar.I32 => "i32",
            Scalar.U32 => "u32",
            Scalar.F32 => "f32",
            Scalar.Q(_, _) => "i32",
        })
        return
    }
    wp(g)
    w(g, match s {
        Scalar.F32 => "F",
        Scalar.I32 => "I",
        Scalar.Q(_, _) => "I",
        _ => "U",
    })
}

// The Mote spelling of a scalar of a gpu struct (q<8, 8>).
#[comptime]
fn wmote_scalar(g: &mut G, s: Scalar) {
    match s {
        Scalar.Q(i, f) => {
            w(g, "q<")
            wd(g, i as u64)
            w(g, ", ")
            wd(g, f as u64)
            w(g, ">")
        }
        Scalar.I32 => w(g, "i32"),
        Scalar.U32 => w(g, "u32"),
        Scalar.Bool => w(g, "bool"),
        Scalar.F32 => w(g, "f32"),
    }
}

// A component read from a Mote place `base` + path: a q as its raw i32.
#[comptime]
fn wread(g: &mut G, s: Scalar, base: &[u8], p: &Path) {
    let q = is_q(s)
    if q {
        w(g, if qbits(s) == 16 { "((" } else { "(" })
    }
    w(g, base)
    w(g, &p.p)
    if p.lane >= 0 {
        w(g, ".lane(")
        wd(g, p.lane as u64)
        w(g, ")")
    }
    if q {
        w(g, if qbits(s) == 16 { " as i16) as i32)" } else { " as i32)" })
    }
}

// A raw value x (text already written by the caller) as the scalar s of a
// gpu struct: the q type from its raw bits.
#[comptime]
fn wto_mote(g: &mut G, s: Scalar, x: &[u8]) {
    if is_q(s) {
        w(g, if qbits(s) == 16 { "((" } else { "(" })
        w(g, x)
        w(g, if qbits(s) == 16 { " as i16) as " } else { " as i32) as " })
        wmote_scalar(g, s)
        w(g, ")")
        return
    }
    w(g, x)
}

// ---- lower --------------------------------------------------------------------

// The shader as Mote source (docs/shader.md §13).
#[comptime]
pub fn lower(h: &Header, l: &Lanes) -> Image {
    var g = G {
        o: [],
        sp: h.sp,
        ind: 0,
        tmp: 0,
        name: h.name,
        uni: [],
        div: 0,
        lp: 0,
        loops: 0,
        stage: 0,
        changed: false,
        dyn_e: NONE,
        dyn_n: 0,
    }
    // what a GPU needs, refused where a compute stage asks for it
    for s in 0..l.stages.len() {
        if l.stages[s].kind == StageKind.Compute {
            refuse_block(l, l.stages[s].body, h.fpu32)
        }
    }
    w(&mut g, "// hal.engines.cpu_lanes: shader ")
    w(&mut g, &h.name)
    w(&mut g, ", ")
    wd(&mut g, LANES as u64)
    w(&mut g, " lanes (docs/shader.md §13)\nuse hal.engines.cpu_lanes as ")
    wp(&mut g)
    w(&mut g, "rt\n")
    if h.gpu {
        w(&mut g, "use gpu as ")
        wp(&mut g)
        w(&mut g, "gpu\n")
    }
    w(&mut g, "\n")
    for k in 0..3 {
        w(&mut g, "pub type ")
        wp(&mut g)
        w(&mut g, if k == 0 { "F = simd<f32, " } else if k == 1 { "I = simd<i32, " } else { "U = simd<u32, " })
        wd(&mut g, LANES as u64)
        w(&mut g, ">\n")
    }
    // the handle: a uniform's copy, a storage buffer's slice
    w(&mut g, "\npub struct ")
    wp(&mut g)
    w(&mut g, "Lanes {")
    for k in 0..l.bindings.len() {
        let b = l.bindings[k]
        if b.kind == BindKind.Texture || b.kind == BindKind.Sampler {
            continue
        }
        w(&mut g, "\n    ")
        w(&mut g, &b.name)
        w(&mut g, ": ")
        if b.kind == BindKind.Storage {
            // a std.gpu buffer's values are a mapped slice (gpu.values_mut)
            if h.gpu {
                w(&mut g, if b.writable { "Option<&mut mapped [" } else { "Option<&mapped [" })
            } else {
                w(&mut g, if b.writable { "Option<&mut [" } else { "Option<&[" })
            }
            welem(&mut g, l, b.ty)
            w(&mut g, "]>,")
        } else {
            wmote_type(&mut g, l, b.ty)
            w(&mut g, ",")
        }
    }
    w(&mut g, "\n    unused__: u8,\n}\n\npub fn ")
    wp(&mut g)
    w(&mut g, "load() -> ")
    wp(&mut g)
    w(&mut g, "Lanes {\n    ")
    wp(&mut g)
    w(&mut g, "Lanes {")
    for k in 0..l.bindings.len() {
        let b = l.bindings[k]
        if b.kind == BindKind.Texture || b.kind == BindKind.Sampler {
            continue
        }
        w(&mut g, " ")
        w(&mut g, &b.name)
        w(&mut g, if b.kind == BindKind.Storage { ": None," } else { ": undefined," })
    }
    w(&mut g, " unused__: 0 }\n}\n")
    for k in 0..l.bindings.len() {
        let b = l.bindings[k]
        if b.kind == BindKind.Texture || b.kind == BindKind.Sampler {
            continue
        }
        w(&mut g, "\npub fn ")
        wp(&mut g)
        w(&mut g, "bind_")
        w(&mut g, &b.name)
        w(&mut g, "(h: &mut ")
        wp(&mut g)
        w(&mut g, "Lanes, v: ")
        if b.kind == BindKind.Storage && h.gpu {
            // a program with std.gpu binds its buffers, as on a GPU engine
            // (docs/shader.md §13): the kernel works on their values
            w(&mut g, if b.writable { "&mut " } else { "&" })
            wp(&mut g)
            w(&mut g, "gpu.Buffer<")
            welem(&mut g, l, b.ty)
            w(&mut g, ">) {\n    h.")
            w(&mut g, &b.name)
            w(&mut g, " = Some(")
            wp(&mut g)
            w(&mut g, if b.writable { "gpu.values_mut(v))\n}\n" } else { "gpu.values(v))\n}\n" })
        } else if b.kind == BindKind.Storage {
            w(&mut g, if b.writable { "&mut [" } else { "&[" })
            welem(&mut g, l, b.ty)
            w(&mut g, "]) {\n    h.")
            w(&mut g, &b.name)
            w(&mut g, " = Some(v)\n}\n")
        } else {
            w(&mut g, "&")
            wmote_type(&mut g, l, b.ty)
            w(&mut g, ") {\n    h.")
            w(&mut g, &b.name)
            w(&mut g, " = v\n}\n")
        }
    }
    w(&mut g, "\npub async fn ")
    wp(&mut g)
    w(&mut g, "readback(h: &")
    wp(&mut g)
    w(&mut g, "Lanes) {}\n")
    for s in 0..l.stages.len() {
        if l.stages[s].kind == StageKind.Compute {
            kernel(&mut g, l, s)
        }
    }
    Image { source: g.o }
}

// A storage binding's element type, as Mote names it.
#[comptime]
fn welem(g: &mut G, l: &Lanes, ty: u16) {
    match l.types[ty as usize].t {
        T.Array(e, _) => wmote_type(g, l, e),
        _ => {}
    }
}

// A gpu type as Mote names it: a struct by its name, a scalar, a simd.
#[comptime]
fn wmote_type(g: &mut G, l: &Lanes, ty: u16) {
    match l.types[ty as usize].t {
        T.Scalar(s) => wmote_scalar(g, s),
        T.Vec(s, n) => {
            w(g, "simd<")
            wmote_scalar(g, s)
            w(g, ", ")
            wd(g, n as u64)
            w(g, ">")
        }
        T.Mat(n, m) => {
            w(g, "[simd<f32, ")
            wd(g, m as u64)
            w(g, ">; ")
            wd(g, n as u64)
            w(g, "]")
        }
        T.Array(e, n) => {
            w(g, "[")
            wmote_type(g, l, e)
            w(g, "; ")
            wd(g, n as u64)
            w(g, "]")
        }
        T.Struct(k) => {
            let nm = l.structs[k as usize].name
            w(g, &nm)
        }
        _ => w(g, "()"),
    }
}

// Textures, samplers: a GPU's (docs/shader.md §12.6), refused at their use
// in a compute stage's body.
#[comptime]
fn refuse_block(l: &Lanes, b: Block, f32: bool) {
    for i in 0..b.len {
        let s = l.stmts[l.kids[(b.first + i) as usize] as usize]
        match s.s {
            S.Let(_, e) => refuse_e(l, e, f32),
            S.Assign(p, e) => {
                refuse_e(l, p, f32)
                refuse_e(l, e, f32)
            }
            S.AssignOp(_, p, e) => {
                refuse_e(l, p, f32)
                refuse_e(l, e, f32)
            }
            S.Eval(e) => refuse_e(l, e, f32),
            S.If(c, t, e) => {
                refuse_e(l, c, f32)
                refuse_block(l, t, f32)
                refuse_block(l, e, f32)
            }
            S.For(_, a, z, body) => {
                refuse_e(l, a, f32)
                refuse_e(l, z, f32)
                refuse_block(l, body, f32)
            }
            S.Match(e, arms) => {
                refuse_e(l, e, f32)
                for j in 0..arms.len {
                    refuse_block(l, l.arms[(arms.first + j) as usize].body, f32)
                }
            }
            _ => {}
        }
    }
}

// Does type ty hold f32?
#[comptime]
fn has_f32(l: &Lanes, ty: u16) -> bool {
    match l.types[ty as usize].t {
        T.Scalar(s) => s == Scalar.F32,
        T.Vec(s, _) => s == Scalar.F32,
        T.Mat(_, _) => true,
        T.Array(e, _) => has_f32(l, e),
        T.Struct(k) => {
            let s = l.structs[k as usize]
            for i in 0..s.fields.len {
                if has_f32(l, l.fields[(s.fields.first + i) as usize].ty) {
                    return true
                }
            }
            false
        }
        _ => false,
    }
}

// What the CPU engine cannot run, at its expression: a texture's
// intrinsics; f32 on a part without it (f32: the part computes in f32).
#[comptime]
fn refuse_e(l: &Lanes, e: u16, f32: bool) {
    if !f32 && has_f32(l, l.exprs[e as usize].ty) {
        error_at(l.exprs[e as usize].sp, "engine 'cpu_lanes' on a part without f32 (CAPS.fpu32): this value holds f32; a lane computes in q<I,F> there (docs/shader.md §12.5)")
    }
    match l.exprs[e as usize].e {
        E.Call(op, r) => {
            if op == Intr.Sample || op == Intr.Read || op == Intr.Write {
                error_at(l.exprs[e as usize].sp, "engine 'cpu_lanes' has no textures: sample, read and write need a GPU engine (a host whose CAPS.gpu is true, docs/shader.md §12.6)")
            }
            for j in 0..r.len {
                refuse_e(l, l.args[(r.first + j) as usize], f32)
            }
        }
        E.Field(b, _) => refuse_e(l, b, f32),
        E.Swizzle(b, _, _) => refuse_e(l, b, f32),
        E.Index(b, i) => {
            refuse_e(l, b, f32)
            refuse_e(l, i, f32)
        }
        E.Unary(_, a) => refuse_e(l, a, f32),
        E.Binary(_, a, b) => {
            refuse_e(l, a, f32)
            refuse_e(l, b, f32)
        }
        E.Convert(a) => refuse_e(l, a, f32),
        E.Splat(a) => refuse_e(l, a, f32),
        E.Construct(r) => {
            for j in 0..r.len {
                refuse_e(l, l.args[(r.first + j) as usize], f32)
            }
        }
        _ => {}
    }
}

// ---- uniformity (docs/shader.md §12.2) ----------------------------------------

#[comptime]
fn uni_e(g: &G, l: &Lanes, e: u16) -> bool {
    match l.exprs[e as usize].e {
        E.Lit(_) => true,
        E.Local(k) => g.uni[k as usize],
        E.Param(k) => l.params[k as usize].builtin == Builtin.WorkgroupId,
        E.Bind(_) => true,
        E.Len(_) => true,
        E.Field(b, _) => uni_e(g, l, b),
        E.Swizzle(b, _, _) => uni_e(g, l, b),
        E.Index(b, i) => uni_e(g, l, b) && uni_e(g, l, i),
        E.Unary(_, a) => uni_e(g, l, a),
        E.Binary(_, a, b) => uni_e(g, l, a) && uni_e(g, l, b),
        E.Convert(a) => uni_e(g, l, a),
        E.Splat(a) => uni_e(g, l, a),
        E.Construct(r) => uni_args(g, l, r),
        E.Call(op, r) => op != Intr.AtomicAdd && op != Intr.SubgroupSum && uni_args(g, l, r),
        E.Position(_) => false,
    }
}

#[comptime]
fn uni_args(g: &G, l: &Lanes, r: Range) -> bool {
    for j in 0..r.len {
        if !uni_e(g, l, l.args[(r.first + j) as usize]) {
            return false
        }
    }
    true
}

// The local a place writes (NONE: a storage element).
#[comptime]
fn place_local(l: &Lanes, e: u16) -> u16 {
    var x = e
    loop {
        match l.exprs[x as usize].e {
            E.Local(k) => return k,
            E.Field(b, _) => { x = b }
            E.Swizzle(b, _, _) => { x = b }
            E.Index(b, _) => { x = b }
            _ => return NONE,
        }
    }
}

// Does a place index with a varying index?
#[comptime]
fn place_varies(g: &G, l: &Lanes, e: u16) -> bool {
    var x = e
    loop {
        match l.exprs[x as usize].e {
            E.Field(b, _) => { x = b }
            E.Swizzle(b, _, _) => { x = b }
            E.Index(b, i) => {
                if !uni_e(g, l, i) {
                    return true
                }
                x = b
            }
            _ => return false,
        }
    }
}

// The locals of a stage that hold one value for every lane: a fixed
// point, every local uniform until an assignment where not every lane may
// run, or of a varying value, makes it vary (docs/shader.md §12.2).
#[comptime]
fn analyze(g: &mut G, l: &Lanes, b: Block) {
    g.uni.clear()
    for _ in 0..l.locals.len() {
        g.uni.push(true)
    }
    g.changed = true
    while g.changed {
        g.changed = false
        g.div = 0
        an_block(g, l, b)
    }
    g.div = 0
}

#[comptime]
fn vary(g: &mut G, k: u16) {
    if k != NONE && g.uni[k as usize] {
        g.uni[k as usize] = false
        g.changed = true
    }
}

#[comptime]
fn an_block(g: &mut G, l: &Lanes, b: Block) {
    let d0 = g.div
    for i in 0..b.len {
        let s = l.stmts[l.kids[(b.first + i) as usize] as usize]
        match s.s {
            S.Let(k, e) => {
                if !uni_e(g, l, e) {
                    vary(g, k)
                }
            }
            S.Assign(pl, e) => {
                let k = place_local(l, pl)
                if g.div > 0 || !uni_e(g, l, e) || place_varies(g, l, pl) {
                    vary(g, k)
                }
            }
            S.AssignOp(_, pl, e) => {
                let k = place_local(l, pl)
                if g.div > 0 || !uni_e(g, l, e) || place_varies(g, l, pl) {
                    vary(g, k)
                }
            }
            S.If(c, t, e) => {
                let u = uni_e(g, l, c)
                if !u {
                    g.div += 1
                }
                an_block(g, l, t)
                an_block(g, l, e)
                if !u {
                    g.div -= 1
                    if exits(l, t) || exits(l, e) {
                        g.div += 1   // lanes left: not every lane runs from here
                    }
                }
            }
            S.For(k, a, z, body) => {
                if !uni_e(g, l, a) || !uni_e(g, l, z) || g.div > 0 {
                    vary(g, k)
                }
                let u = g.uni[k as usize]
                if !u {
                    g.div += 1
                }
                g.div += 1   // a break or continue may leave lanes behind
                an_block(g, l, body)
                g.div -= 1
                if !u {
                    g.div -= 1
                }
                if returns_in(l, body) {
                    g.div += 1
                }
            }
            S.Match(e, arms) => {
                let u = uni_e(g, l, e)
                if !u {
                    g.div += 1
                }
                var ex = false
                for j in 0..arms.len {
                    let a = l.arms[(arms.first + j) as usize]
                    an_block(g, l, a.body)
                    ex = ex || exits(l, a.body)
                }
                if !u {
                    g.div -= 1
                    if ex {
                        g.div += 1
                    }
                }
            }
            _ => {}
        }
    }
    // a block's lanes that left stay gone to the end of the enclosing one
    if g.div < d0 {
        g.div = d0
    }
}

// Does block b hold a return, break or continue (lanes may leave in it)?
// With only_ret, a return only (a for's own break and continue end in it).
#[comptime]
fn leaves(l: &Lanes, b: Block, only_ret: bool) -> bool {
    for i in 0..b.len {
        let s = l.stmts[l.kids[(b.first + i) as usize] as usize]
        var r = false
        match s.s {
            S.Return(_) => { r = true }
            S.Break => { r = !only_ret }
            S.Continue => { r = !only_ret }
            S.If(_, t, e) => { r = leaves(l, t, only_ret) || leaves(l, e, only_ret) }
            S.For(_, _, _, body) => { r = leaves(l, body, true) }
            S.Match(_, arms) => {
                for j in 0..arms.len {
                    r = r || leaves(l, l.arms[(arms.first + j) as usize].body, only_ret)
                }
            }
            _ => {}
        }
        if r {
            return true
        }
    }
    false
}

#[comptime]
fn exits(l: &Lanes, b: Block) -> bool {
    leaves(l, b, false)
}

#[comptime]
fn returns_in(l: &Lanes, b: Block) -> bool {
    leaves(l, b, true)
}

// ---- the kernel -----------------------------------------------------------------

// fn S__run_STAGE(h, groups): every workgroup, LANES invocations a pass.
#[comptime]
fn kernel(g: &mut G, l: &Lanes, s: usize) {
    let st = l.stages[s]
    g.stage = s
    g.tmp = 0
    g.loops = 0
    g.lp = 0
    analyze(g, l, st.body)
    w(g, "\n// compute ")
    w(g, &st.name)
    w(g, ", workgroup ")
    wd(g, st.workgroup as u64)
    w(g, "\n#[noinline]\npub fn ")
    wp(g)
    w(g, "run_")
    w(g, &st.name)
    w(g, "(h: &mut ")
    wp(g)
    w(g, "Lanes, groups: u32) {")
    g.ind = 1
    // the storage buffers the stage uses, bound (the compiler checked it
    // where it can; a handle a function was given is checked here)
    for k in 0..l.bindings.len() {
        let b = l.bindings[k]
        if b.kind != BindKind.Storage || ((st.reads | st.writes) >> (k as u32)) & 1 == 0 {
            continue
        }
        nl(g)
        w(g, "let b")
        wd(g, k as u64)
        w(g, " = match h.")
        w(g, &b.name)
        w(g, " {")
        g.ind += 1
        nl(g)
        w(g, "Some(s) => s,")
        nl(g)
        w(g, "None => {")
        g.ind += 1
        nl(g)
        w(g, "assert(false)")
        nl(g)
        w(g, "return")
        g.ind -= 1
        nl(g)
        w(g, "},")
        g.ind -= 1
        nl(g)
        w(g, "}")
    }
    nl(g)
    w(g, "let iota = ")
    wp(g)
    w(g, "U.from([")
    for k in 0..LANES {
        if k > 0 {
            w(g, ", ")
        }
        wd(g, k as u64)
    }
    w(g, "])")
    nl(g)
    // the phases: the top-level statements between barriers (§12.3)
    var cuts: [u16; ..17] = []
    for i in 0..st.body.len {
        if is_barrier(l, l.kids[(st.body.first + i) as usize] as usize) {
            if cuts.len() == 16 {
                error_at(l.stmts[l.kids[(st.body.first + i) as usize] as usize].sp, "engine 'cpu_lanes' runs a stage with at most 16 barriers")
            }
            cuts.push(i)
        }
    }
    cuts.push(st.body.len)
    let nc = (st.workgroup + LANES - 1) / LANES
    // the locals one phase declares and a later one reads, kept per pass
    var phase_of: [u8; ..64] = []
    var cross: [bool; ..64] = []
    for _ in 0..l.locals.len() {
        phase_of.push(0xFF)
        cross.push(false)
    }
    var ph: u32 = 0
    for i in 0..st.body.len {
        if ph < (cuts.len() as u32) && i == cuts[ph as usize] {
            ph += 1
        }
        let s = l.stmts[l.kids[(st.body.first + i) as usize] as usize]
        match s.s {
            S.Let(k, _) => { phase_of[k as usize] = ph as u8 }
            _ => {}
        }
        mark_cross(l, l.kids[(st.body.first + i) as usize] as usize, ph as u8, &phase_of, &mut cross)
    }
    w(g, "for wg in 0..groups {")
    g.ind += 1
    let phases = cuts.len()
    if phases > 1 {
        nl(g)
        w(g, "var sx_: [")
        wp(g)
        w(g, "U; ")
        wd(g, nc as u64)
        w(g, "] = undefined")
        nl(g)
        w(g, "var sa_: [")
        wp(g)
        w(g, "U; ")
        wd(g, nc as u64)
        w(g, "] = undefined")
        for k in 0..l.locals.len() {
            if !cross[k] {
                continue
            }
            for c in 0..ncomp(l, l.locals[k].ty) {
                nl(g)
                w(g, "var sv")
                wd(g, k as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, ": [")
                wtype(g, csc(l, l.locals[k].ty, c), g.uni[k])
                w(g, "; ")
                wd(g, nc as u64)
                w(g, "] = undefined")
            }
        }
    }
    nl(g)
    w(g, "var c: u32 = 0")
    var from_i: u16 = 0
    for p in 0..phases {
        let to_i = cuts[p]
        nl(g)
        w(g, "c = 0")
        nl(g)
        w(g, "while c < ")
        wd(g, st.workgroup as u64)
        w(g, " {")
        g.ind += 1
        nl(g)
        w(g, "let base = wg * ")
        wd(g, st.workgroup as u64)
        w(g, " + c")
        nl(g)
        w(g, "let id_ = ")
        wp(g)
        w(g, "U.splat(base) +% iota")
        nl(g)
        w(g, "let lid_ = ")
        wp(g)
        w(g, "U.splat(c) +% iota")
        if p == 0 {
            nl(g)
            w(g, "var ex_ = (iota < ")
            wp(g)
            w(g, "U.splat(")
            wd(g, st.workgroup as u64)
            w(g, " - c)).bits()")
            nl(g)
            w(g, "var al_ = ex_")
        } else {
            // after a barrier: the pass's lanes and locals as the last phase left them
            nl(g)
            w(g, "let ci = (c / ")
            wd(g, LANES as u64)
            w(g, ") as usize")
            nl(g)
            w(g, "var al_ = sa_[ci]")
            nl(g)
            w(g, "var ex_ = al_")
            for k in 0..l.locals.len() {
                if !cross[k] || (phase_of[k] as usize) >= p {
                    continue
                }
                for c in 0..ncomp(l, l.locals[k].ty) {
                    nl(g)
                    w(g, "var v")
                    wd(g, k as u64)
                    w(g, "_")
                    wd(g, c as u64)
                    w(g, " = sv")
                    wd(g, k as u64)
                    w(g, "_")
                    wd(g, c as u64)
                    w(g, "[ci]")
                }
            }
        }
        g.div = 0
        let part = Block { first: st.body.first + from_i, len: to_i - from_i }
        gen_block(g, l, part)
        if p + 1 < phases {
            nl(g)
            w(g, "let co = (c / ")
            wd(g, LANES as u64)
            w(g, ") as usize")
            nl(g)
            w(g, "sa_[co] = al_")
            for k in 0..l.locals.len() {
                if !cross[k] || (phase_of[k] as usize) > p {
                    continue
                }
                for c in 0..ncomp(l, l.locals[k].ty) {
                    nl(g)
                    w(g, "sv")
                    wd(g, k as u64)
                    w(g, "_")
                    wd(g, c as u64)
                    w(g, "[co] = v")
                    wd(g, k as u64)
                    w(g, "_")
                    wd(g, c as u64)
                }
            }
        }
        nl(g)
        w(g, "c += ")
        wd(g, LANES as u64)
        g.ind -= 1
        nl(g)
        w(g, "}")
        from_i = to_i + 1   // past the barrier
    }
    g.ind -= 1
    nl(g)
    w(g, "}")
    g.ind = 0
    nl(g)
    w(g, "}\n")
}

// Is statement k a barrier()?
#[comptime]
fn is_barrier(l: &Lanes, k: usize) -> bool {
    match l.stmts[k].s {
        S.Eval(e) => match l.exprs[e as usize].e {
            E.Call(op, _) => op == Intr.Barrier,
            _ => false,
        },
        _ => false,
    }
}

// Marks the locals statement k (of phase ph) reads that an earlier phase declared.
#[comptime]
fn mark_cross(l: &Lanes, k: usize, ph: u8, phase_of: &[u8; ..64], cross: &mut [bool; ..64]) {
    match l.stmts[k].s {
        S.Let(_, e) => mark_e(l, e, ph, phase_of, cross),
        S.Assign(a, b) => {
            mark_e(l, a, ph, phase_of, cross)
            mark_e(l, b, ph, phase_of, cross)
        }
        S.AssignOp(_, a, b) => {
            mark_e(l, a, ph, phase_of, cross)
            mark_e(l, b, ph, phase_of, cross)
        }
        S.Eval(e) => mark_e(l, e, ph, phase_of, cross),
        S.Return(e) => {
            if e != NONE {
                mark_e(l, e, ph, phase_of, cross)
            }
        }
        S.If(c, t, e) => {
            mark_e(l, c, ph, phase_of, cross)
            mark_b(l, t, ph, phase_of, cross)
            mark_b(l, e, ph, phase_of, cross)
        }
        S.For(_, a, z, body) => {
            mark_e(l, a, ph, phase_of, cross)
            mark_e(l, z, ph, phase_of, cross)
            mark_b(l, body, ph, phase_of, cross)
        }
        S.Match(e, arms) => {
            mark_e(l, e, ph, phase_of, cross)
            for j in 0..arms.len {
                mark_b(l, l.arms[(arms.first + j) as usize].body, ph, phase_of, cross)
            }
        }
        _ => {}
    }
}

#[comptime]
fn mark_b(l: &Lanes, b: Block, ph: u8, phase_of: &[u8; ..64], cross: &mut [bool; ..64]) {
    for i in 0..b.len {
        mark_cross(l, l.kids[(b.first + i) as usize] as usize, ph, phase_of, cross)
    }
}

#[comptime]
fn mark_e(l: &Lanes, e: u16, ph: u8, phase_of: &[u8; ..64], cross: &mut [bool; ..64]) {
    match l.exprs[e as usize].e {
        E.Local(k) => {
            if phase_of[k as usize] != 0xFF && phase_of[k as usize] < ph {
                cross[k as usize] = true
            }
        }
        E.Field(b, _) => mark_e(l, b, ph, phase_of, cross),
        E.Swizzle(b, _, _) => mark_e(l, b, ph, phase_of, cross),
        E.Index(b, i) => {
            mark_e(l, b, ph, phase_of, cross)
            mark_e(l, i, ph, phase_of, cross)
        }
        E.Unary(_, a) => mark_e(l, a, ph, phase_of, cross),
        E.Binary(_, a, b) => {
            mark_e(l, a, ph, phase_of, cross)
            mark_e(l, b, ph, phase_of, cross)
        }
        E.Convert(a) => mark_e(l, a, ph, phase_of, cross),
        E.Splat(a) => mark_e(l, a, ph, phase_of, cross),
        E.Construct(r) => {
            for j in 0..r.len {
                mark_e(l, l.args[(r.first + j) as usize], ph, phase_of, cross)
            }
        }
        E.Call(_, r) => {
            for j in 0..r.len {
                mark_e(l, l.args[(r.first + j) as usize], ph, phase_of, cross)
            }
        }
        _ => {}
    }
}

#[comptime]
fn gen_block(g: &mut G, l: &Lanes, b: Block) {
    let d0 = g.div
    for i in 0..b.len {
        gen_stmt(g, l, l.kids[(b.first + i) as usize] as usize)
    }
    if g.div < d0 {
        g.div = d0
    }
}

// A comment with the statement's position, so the source reads with the
// shader beside it.
#[comptime]
fn wat(g: &mut G, sp: Span) {
    nl(g)
    w(g, "// @")
    wd(g, sp.line as u64)
    w(g, ":")
    wd(g, sp.col as u64)
}

#[comptime]
fn gen_stmt(g: &mut G, l: &Lanes, k: usize) {
    let st = l.stmts[k]
    wat(g, st.sp)
    match st.s {
        S.Let(v, e) => {
            let x = gen_e(g, l, e)
            let u = g.uni[v as usize]
            let y = if u { x } else { to_var(g, l, x) }
            for c in 0..y.n {
                nl(g)
                w(g, "var v")
                wd(g, v as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, ": ")
                wtype(g, csc(l, y.ty, c), u)
                w(g, " = ")
                wcomp(g, y, c)
            }
        }
        S.Assign(pl, e) => {
            let x = gen_e(g, l, e)
            store(g, l, pl, x)
        }
        S.AssignOp(op, pl, e) => {
            let a = gen_e(g, l, pl)
            let b = gen_e(g, l, e)
            let x = binop(g, l, op, a, b, l.exprs[pl as usize].ty)
            store(g, l, pl, x)
        }
        S.Eval(e) => {
            let ev = gen_e(g, l, e)
            let _ = ev
        }
        S.If(c, t, e) => {
            let cv = gen_e(g, l, c)
            gen_if(g, l, cv, t, e)
        }
        S.For(v, a, z, body) => gen_for(g, l, v, a, z, body),
        S.Match(e, arms) => gen_match(g, l, e, arms),
        S.Return(_) => {
            nl(g)
            w(g, "al_ = al_ & ~ex_")
            nl(g)
            w(g, "ex_ = ")
            wp(g)
            w(g, "U.splat(0)")
        }
        S.Break => {
            nl(g)
            w(g, "bk")
            wd(g, g.lp as u64)
            w(g, " = bk")
            wd(g, g.lp as u64)
            w(g, " | ex_")
            nl(g)
            w(g, "ex_ = ")
            wp(g)
            w(g, "U.splat(0)")
        }
        S.Continue => {
            nl(g)
            w(g, "ct")
            wd(g, g.lp as u64)
            w(g, " = ct")
            wd(g, g.lp as u64)
            w(g, " | ex_")
            nl(g)
            w(g, "ex_ = ")
            wp(g)
            w(g, "U.splat(0)")
        }
    }
}

// What ex_ is after a branch: the lanes that ran before it and are left.
#[comptime]
fn wrestore(g: &mut G, saved: u32) {
    nl(g)
    w(g, "ex_ = s")
    wd(g, saved as u64)
    w(g, " & al_")
    if g.lp != 0 {
        w(g, " & ~bk")
        wd(g, g.lp as u64)
        w(g, " & ~ct")
        wd(g, g.lp as u64)
    }
}

#[comptime]
fn gen_if(g: &mut G, l: &Lanes, c: V, t: Block, e: Block) {
    if c.uni {
        nl(g)
        w(g, "if ")
        wcomp(g, c, 0)
        w(g, " {")
        g.ind += 1
        gen_block(g, l, t)
        g.ind -= 1
        nl(g)
        w(g, "}")
        if e.len > 0 {
            w(g, " else {")
            g.ind += 1
            gen_block(g, l, e)
            g.ind -= 1
            nl(g)
            w(g, "}")
        }
        return
    }
    let sv = new_tmp(g)
    nl(g)
    w(g, "let s")
    wd(g, sv as u64)
    w(g, " = ex_")
    nl(g)
    w(g, "ex_ = s")
    wd(g, sv as u64)
    w(g, " & ")
    wcomp(g, c, 0)
    nl(g)
    w(g, "if ")
    wp(g)
    w(g, "rt.any(ex_) {")
    g.ind += 1
    g.div += 1
    gen_block(g, l, t)
    g.div -= 1
    g.ind -= 1
    nl(g)
    w(g, "}")
    if e.len > 0 {
        nl(g)
        w(g, "ex_ = s")
        wd(g, sv as u64)
        w(g, " & ~")
        wcomp(g, c, 0)
        w(g, " & al_")
        if g.lp != 0 {
            w(g, " & ~bk")
            wd(g, g.lp as u64)
            w(g, " & ~ct")
            wd(g, g.lp as u64)
        }
        nl(g)
        w(g, "if ")
        wp(g)
        w(g, "rt.any(ex_) {")
        g.ind += 1
        g.div += 1
        gen_block(g, l, e)
        g.div -= 1
        g.ind -= 1
        nl(g)
        w(g, "}")
    }
    wrestore(g, sv)
    if exits(l, t) || exits(l, e) {
        g.div += 1
    }
}

#[comptime]
fn gen_for(g: &mut G, l: &Lanes, v: u16, a: u16, z: u16, body: Block) {
    let av = gen_e(g, l, a)
    let zv = gen_e(g, l, z)
    let u = g.uni[v as usize]
    let outer = g.lp
    g.loops += 1
    let n = g.loops
    let sv = new_tmp(g)
    nl(g)
    w(g, "let s")
    wd(g, sv as u64)
    w(g, " = ex_")
    nl(g)
    w(g, "var bk")
    wd(g, n as u64)
    w(g, " = ")
    wp(g)
    w(g, "U.splat(0)")
    nl(g)
    w(g, "var ct")
    wd(g, n as u64)
    w(g, " = ")
    wp(g)
    w(g, "U.splat(0)")
    let s = csc(l, l.locals[v as usize].ty, 0)
    let a2 = if u { av } else { to_var(g, l, av) }
    let z2 = if u { zv } else { to_var(g, l, zv) }
    nl(g)
    w(g, "var v")
    wd(g, v as u64)
    w(g, "_0: ")
    wtype(g, s, u)
    w(g, " = ")
    wcomp(g, a2, 0)
    nl(g)
    w(g, "loop {")
    g.ind += 1
    nl(g)
    w(g, "ct")
    wd(g, n as u64)
    w(g, " = ")
    wp(g)
    w(g, "U.splat(0)")
    nl(g)
    w(g, "ex_ = s")
    wd(g, sv as u64)
    w(g, " & al_ & ~bk")
    wd(g, n as u64)
    if u {
        nl(g)
        w(g, "if v")
        wd(g, v as u64)
        w(g, "_0 >= ")
        wcomp(g, z2, 0)
        w(g, " || !")
        wp(g)
        w(g, "rt.any(ex_) {")
    } else {
        w(g, " & (v")
        wd(g, v as u64)
        w(g, "_0 < ")
        wcomp(g, z2, 0)
        w(g, ").bits()")
        nl(g)
        w(g, "if !")
        wp(g)
        w(g, "rt.any(ex_) {")
    }
    g.ind += 1
    nl(g)
    w(g, "break")
    g.ind -= 1
    nl(g)
    w(g, "}")
    g.lp = n
    g.div += 1
    if !u {
        g.div += 1
    }
    gen_block(g, l, body)
    g.div -= 1
    if !u {
        g.div -= 1
    }
    g.lp = outer
    nl(g)
    w(g, "v")
    wd(g, v as u64)
    w(g, "_0 = v")
    wd(g, v as u64)
    w(g, "_0 +% ")
    if u {
        w(g, "1")
    } else {
        wtype(g, s, false)
        w(g, ".splat(1)")
    }
    g.ind -= 1
    nl(g)
    w(g, "}")
    // after the loop: the lanes that entered it and are left
    nl(g)
    w(g, "ex_ = s")
    wd(g, sv as u64)
    w(g, " & al_")
    if outer != 0 {
        w(g, " & ~bk")
        wd(g, outer as u64)
        w(g, " & ~ct")
        wd(g, outer as u64)
    }
    if returns_in(l, body) {
        g.div += 1
    }
}

// match: a chain of ifs on the arms' values (docs/shader.md §12.2).
#[comptime]
fn gen_match(g: &mut G, l: &Lanes, e: u16, arms: Range) {
    let x = gen_e(g, l, e)
    let s = csc(l, x.ty, 0)
    gen_arms(g, l, x, s, arms, 0)
}

#[comptime]
fn gen_arms(g: &mut G, l: &Lanes, x: V, s: Scalar, arms: Range, j: u16) {
    if j >= arms.len {
        return
    }
    let a = l.arms[(arms.first + j) as usize]
    if a.default || a.pats.len == 0 {
        gen_block(g, l, a.body)
        return
    }
    // the condition: x equals one of the arm's values
    let t = new_tmp(g)
    let bt = bool_ty(l)
    nl(g)
    w(g, "let t")
    wd(g, t as u64)
    w(g, "_0: ")
    wtype(g, Scalar.Bool, x.uni)
    w(g, " = ")
    for i in 0..a.pats.len {
        if i > 0 {
            w(g, if x.uni { " || " } else { " | " })
        }
        w(g, "(")
        wcomp(g, x, 0)
        w(g, " == ")
        let v = l.pats[(a.pats.first + i) as usize]
        if x.uni {
            wlit_bits(g, s, v)
        } else {
            wtype(g, s, false)
            w(g, ".splat(")
            wlit_bits(g, s, v)
            w(g, ")")
        }
        w(g, if x.uni { ")" } else { ").bits()" })
    }
    let cv = V { pre: b't', id: t, first: 0, n: 1, uni: x.uni, ty: bt }
    // the else branch is the remaining arms: generated in place
    if cv.uni {
        nl(g)
        w(g, "if ")
        wcomp(g, cv, 0)
        w(g, " {")
        g.ind += 1
        gen_block(g, l, a.body)
        g.ind -= 1
        nl(g)
        w(g, "} else {")
        g.ind += 1
        gen_arms(g, l, x, s, arms, j + 1)
        g.ind -= 1
        nl(g)
        w(g, "}")
        return
    }
    let sv = new_tmp(g)
    nl(g)
    w(g, "let s")
    wd(g, sv as u64)
    w(g, " = ex_")
    nl(g)
    w(g, "ex_ = s")
    wd(g, sv as u64)
    w(g, " & ")
    wcomp(g, cv, 0)
    nl(g)
    w(g, "if ")
    wp(g)
    w(g, "rt.any(ex_) {")
    g.ind += 1
    g.div += 1
    gen_block(g, l, a.body)
    g.ind -= 1
    nl(g)
    w(g, "}")
    nl(g)
    w(g, "ex_ = s")
    wd(g, sv as u64)
    w(g, " & ~")
    wcomp(g, cv, 0)
    w(g, " & al_")
    if g.lp != 0 {
        w(g, " & ~bk")
        wd(g, g.lp as u64)
        w(g, " & ~ct")
        wd(g, g.lp as u64)
    }
    nl(g)
    w(g, "if ")
    wp(g)
    w(g, "rt.any(ex_) {")
    g.ind += 1
    gen_arms(g, l, x, s, arms, j + 1)
    g.ind -= 1
    nl(g)
    w(g, "}")
    g.div -= 1
    wrestore(g, sv)
}

#[comptime]
fn bool_ty(l: &Lanes) -> u16 {
    for i in 0..l.types.len() {
        match l.types[i].t {
            T.Scalar(s) => {
                if s == Scalar.Bool {
                    return i as u16
                }
            }
            _ => {}
        }
    }
    0
}

// A literal's bits as Mote writes a uniform component of scalar s.
#[comptime]
fn wlit_bits(g: &mut G, s: Scalar, v: u64) {
    match s {
        Scalar.Bool => w(g, if v != 0 { "true" } else { "false" }),
        Scalar.I32 => wsigned(g, v, 32),
        Scalar.U32 => wd(g, v),
        Scalar.Q(i, f) => wsigned(g, v, (i as u32) + (f as u32)),
        Scalar.F32 => wd(g, v),
    }
}

// ---- values ---------------------------------------------------------------------

// A uniform value made a varying one: every component splatted.
#[comptime]
fn to_var(g: &mut G, l: &Lanes, x: V) -> V {
    if !x.uni {
        return x
    }
    let t = new_tmp(g)
    for c in 0..x.n {
        let s = csc(l, x.ty, c)
        nl(g)
        w(g, "let t")
        wd(g, t as u64)
        w(g, "_")
        wd(g, c as u64)
        w(g, ": ")
        wtype(g, s, false)
        w(g, " = ")
        wtype(g, s, false)
        w(g, ".splat(")
        if s == Scalar.Bool {
            w(g, "if ")
            wcomp(g, x, c)
            w(g, " { 0xFFFF_FFFF } else { 0 })")
        } else {
            wcomp(g, x, c)
            w(g, ")")
        }
    }
    V { pre: b't', id: t, first: 0, n: x.n, uni: false, ty: x.ty }
}

// A new temporary of type ty, uniform or varying, its components to be
// written by the caller after "let tN_c: T = ".
#[comptime]
fn wlet(g: &mut G, l: &Lanes, t: u32, c: u32, ty: u16, uni: bool) {
    nl(g)
    w(g, "let t")
    wd(g, t as u64)
    w(g, "_")
    wd(g, c as u64)
    w(g, ": ")
    wtype(g, csc(l, ty, c), uni)
    w(g, " = ")
}

#[comptime]
fn gen_e(g: &mut G, l: &Lanes, e: u16) -> V {
    let x = l.exprs[e as usize]
    match x.e {
        E.Lit(k) => {
            let t = new_tmp(g)
            let s = csc(l, x.ty, 0)
            wlet(g, l, t, 0, x.ty, true)
            let lit = l.lits[k as usize]
            if s == Scalar.F32 {
                w(g, &lit.text)
            } else {
                wlit_bits(g, s, lit.bits)
            }
            V { pre: b't', id: t, first: 0, n: 1, uni: true, ty: x.ty }
        }
        E.Local(k) => V { pre: b'v', id: k as u32, first: 0, n: ncomp(l, x.ty), uni: g.uni[k as usize], ty: x.ty },
        E.Param(k) => {
            let t = new_tmp(g)
            let b = l.params[k as usize].builtin
            if b == Builtin.WorkgroupId {
                wlet(g, l, t, 0, x.ty, true)
                w(g, "wg")
                return V { pre: b't', id: t, first: 0, n: 1, uni: true, ty: x.ty }
            }
            wlet(g, l, t, 0, x.ty, false)
            w(g, if b == Builtin.LocalId { "lid_" } else { "id_" })
            V { pre: b't', id: t, first: 0, n: 1, uni: false, ty: x.ty }
        }
        E.Bind(k) => {
            // a uniform or push binding's value: its components from the handle
            let t = new_tmp(g)
            let n = ncomp(l, x.ty)
            for c in 0..n {
                var p = Path { p: [], lane: -1 }
                cpath(l, x.ty, c, &mut p)
                wlet(g, l, t, c, x.ty, true)
                var base: [u8; ..48] = []
                for ch in "h." {
                    base.push(ch)
                }
                for ch in &l.bindings[k as usize].name {
                    base.push(ch)
                }
                wread(g, csc(l, x.ty, c), &base, &p)
            }
            V { pre: b't', id: t, first: 0, n: n, uni: true, ty: x.ty }
        }
        E.Field(b, f) => {
            // a field of a uniform or push binding: only its own components read
            let root = bind_root(l, e)
            if root != NONE {
                return bind_read(g, l, root, bind_at(l, e), x.ty)
            }
            let v = gen_e(g, l, b)
            let at = field_at(l, l.exprs[b as usize].ty, f)
            V { pre: v.pre, id: v.id, first: v.first + at, n: ncomp(l, x.ty), uni: v.uni, ty: x.ty }
        }
        E.Swizzle(b, n, sel) => {
            let v = gen_e(g, l, b)
            let t = new_tmp(g)
            for j in 0..n {
                let lane = ((sel >> (2 * j)) & 3) as u32
                wlet(g, l, t, j as u32, x.ty, v.uni)
                wcomp(g, v, lane)
            }
            V { pre: b't', id: t, first: 0, n: n as u32, uni: v.uni, ty: x.ty }
        }
        E.Index(b, i) => gen_index(g, l, x.ty, b, i),
        E.Len(k) => {
            let t = new_tmp(g)
            wlet(g, l, t, 0, x.ty, true)
            w(g, "(b")
            wd(g, k as u64)
            w(g, ".len() as u32)")
            V { pre: b't', id: t, first: 0, n: 1, uni: true, ty: x.ty }
        }
        E.Unary(op, a) => {
            let v = gen_e(g, l, a)
            unop(g, l, op, v, x.ty)
        }
        E.Binary(op, a, b) => {
            let av = gen_e(g, l, a)
            let bv = gen_e(g, l, b)
            binop(g, l, op, av, bv, x.ty)
        }
        E.Convert(a) => {
            let v = gen_e(g, l, a)
            convert(g, l, v, x.ty)
        }
        E.Splat(a) => {
            let v = gen_e(g, l, a)
            let t = new_tmp(g)
            let n = ncomp(l, x.ty)
            for c in 0..n {
                wlet(g, l, t, c, x.ty, v.uni)
                wcomp(g, v, 0)
            }
            V { pre: b't', id: t, first: 0, n: n, uni: v.uni, ty: x.ty }
        }
        E.Construct(r) => {
            // the components of the arguments, one after another
            var vs: [V; ..64] = []
            var u = true
            for j in 0..r.len {
                let v = gen_e(g, l, l.args[(r.first + j) as usize])
                u = u && v.uni
                vs.push(v)
            }
            let t = new_tmp(g)
            var c: u32 = 0
            for j in 0..vs.len() {
                let v = if u { vs[j] } else { to_var(g, l, vs[j]) }
                for k in 0..v.n {
                    wlet(g, l, t, c, x.ty, u)
                    wcomp(g, v, k)
                    c += 1
                }
            }
            V { pre: b't', id: t, first: 0, n: c, uni: u, ty: x.ty }
        }
        E.Call(op, r) => gen_call(g, l, op, r, x.ty),
        E.Position(_) => V { pre: b't', id: 0, first: 0, n: 0, uni: true, ty: x.ty },
    }
}

// The uniform or push binding a chain of fields reaches from, else NONE.
#[comptime]
fn bind_root(l: &Lanes, e: u16) -> u16 {
    match l.exprs[e as usize].e {
        E.Field(b, _) => bind_root(l, b),
        E.Bind(k) => {
            let kind = l.bindings[k as usize].kind
            if kind == BindKind.Uniform || kind == BindKind.Push { k as u16 } else { NONE }
        }
        _ => NONE,
    }
}

// The first component of that chain within its binding's struct.
#[comptime]
fn bind_at(l: &Lanes, e: u16) -> u32 {
    match l.exprs[e as usize].e {
        E.Field(b, f) => bind_at(l, b) + field_at(l, l.exprs[b as usize].ty, f),
        _ => 0,
    }
}

// The components at .. at + ncomp(ty) of uniform binding k, from the handle.
#[comptime]
fn bind_read(g: &mut G, l: &Lanes, k: u16, at: u32, ty: u16) -> V {
    let bty = l.bindings[k as usize].ty
    let n = ncomp(l, ty)
    let t = new_tmp(g)
    var base: [u8; ..48] = []
    for ch in "h." {
        base.push(ch)
    }
    for ch in &l.bindings[k as usize].name {
        base.push(ch)
    }
    for c in 0..n {
        var p = Path { p: [], lane: -1 }
        cpath(l, bty, at + c, &mut p)
        wlet(g, l, t, c, ty, true)
        wread(g, csc(l, bty, at + c), &base, &p)
    }
    V { pre: b't', id: t, first: 0, n: n, uni: true, ty: ty }
}

// a[i]: a storage buffer's element (each running lane's), a local array's,
// a matrix's column, a vector's lane.
#[comptime]
fn gen_index(g: &mut G, l: &Lanes, ty: u16, b: u16, i: u16) -> V {
    let iv = gen_e(g, l, i)
    let n = ncomp(l, ty)
    match l.exprs[b as usize].e {
        E.Bind(k) => return load(g, l, k as u32, ty, iv),
        _ => {}
    }
    let bv = gen_e(g, l, b)
    // a constant index: the components themselves
    match l.exprs[i as usize].e {
        E.Lit(k) => {
            let at = (l.lits[k as usize].bits as u32) * n
            if at + n <= bv.n {
                return V { pre: bv.pre, id: bv.id, first: bv.first + at, n: n, uni: bv.uni, ty: ty }
            }
        }
        _ => {}
    }
    // any index: a chain of selects over the elements
    let count = bv.n / n
    let u = bv.uni && iv.uni
    let src = if u { bv } else { to_var(g, l, bv) }
    let idx = if u { iv } else { to_var(g, l, iv) }
    let isc = csc(l, iv.ty, 0)
    let t = new_tmp(g)
    for c in 0..n {
        let s = csc(l, ty, c)
        nl(g)
        w(g, "var t")
        wd(g, t as u64)
        w(g, "_")
        wd(g, c as u64)
        w(g, ": ")
        wtype(g, s, u)
        w(g, " = ")
        wcomp(g, src, c)
        for j in 1..count {
            var mb: u32 = 0
            if !u {
                mb = new_tmp(g)
                nl(g)
                w(g, "let m")
                wd(g, mb as u64)
                w(g, " = (")
                wcomp(g, idx, 0)
                w(g, " == ")
                wtype(g, isc, false)
                w(g, ".splat(")
                wd(g, j as u64)
                w(g, ")).bits()")
            }
            nl(g)
            w(g, "t")
            wd(g, t as u64)
            w(g, "_")
            wd(g, c as u64)
            w(g, " = ")
            if u {
                w(g, "if ")
                wcomp(g, idx, 0)
                w(g, " == ")
                wd(g, j as u64)
                w(g, " { ")
                wcomp(g, src, j * n + c)
                w(g, " } else { t")
                wd(g, t as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, " }")
            } else {
                wmask_m(g, s, mb)
                w(g, ".select(")
                wcomp(g, src, j * n + c)
                w(g, ", t")
                wd(g, t as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, ")")
            }
        }
    }
    V { pre: b't', id: t, first: 0, n: n, uni: u, ty: ty }
}

// The mask that selects components of scalar s, from the lanes of bits
// (a simd<u32, 4> of all ones or zero, by its name): a comparison of a
// vector of s's lanes (a mask is typed by its lanes, docs/simd.md §2.1).
#[comptime]
fn wmask_bits(g: &mut G, s: Scalar, bits: &[u8]) {
    let fl = s == Scalar.F32
    let u = !fl && !(s == Scalar.I32 || is_q(s))
    if u {
        w(g, "(")
        w(g, bits)
        w(g, " != ")
        wp(g)
        w(g, "U.splat(0))")
        return
    }
    w(g, "(")
    wp(g)
    w(g, if fl { "F.from([" } else { "I.from([" })
    for k in 0..LANES {
        if k > 0 {
            w(g, ", ")
        }
        // a lane's bits converted: 0 stays 0, all ones becomes -1 or 2^32
        w(g, bits)
        w(g, ".lane(")
        wd(g, k as u64)
        w(g, if fl { ") as f32" } else { ") as i32" })
    }
    w(g, "]) != ")
    wp(g)
    w(g, if fl { "F.splat(0.0))" } else { "I.splat(0))" })
}

// The same from the bits named m<id>.
#[comptime]
fn wmask_m(g: &mut G, s: Scalar, id: u32) {
    var name: [u8; ..24] = []
    name.push(b'm')
    for ch in &dec(id as u64) {
        name.push(ch)
    }
    wmask_bits(g, s, &name)
}

// b[i] of storage buffer k: per running lane, its element's components.
#[comptime]
fn load(g: &mut G, l: &Lanes, k: u32, ty: u16, iv: V) -> V {
    let n = ncomp(l, ty)
    let t = new_tmp(g)
    if iv.uni {
        // one element for every lane: read once, when some lane runs
        nl(g)
        w(g, "var e")
        wd(g, t as u64)
        w(g, ": ")
        wmote_type(g, l, ty)
        w(g, " = undefined")
        nl(g)
        w(g, "if ")
        wp(g)
        w(g, "rt.any(ex_) {")
        g.ind += 1
        nl(g)
        w(g, "e")
        wd(g, t as u64)
        w(g, " = b")
        wd(g, k as u64)
        w(g, "[")
        wcomp(g, iv, 0)
        w(g, " as usize]")
        g.ind -= 1
        nl(g)
        w(g, "}")
        var base: [u8; ..24] = []
        base.push(b'e')
        for ch in &dec(t as u64) {
            base.push(ch)
        }
        for c in 0..n {
            var p = Path { p: [], lane: -1 }
            cpath(l, ty, c, &mut p)
            wlet(g, l, t, c, ty, true)
            wread(g, csc(l, ty, c), &base, &p)
        }
        return V { pre: b't', id: t, first: 0, n: n, uni: true, ty: ty }
    }
    for c in 0..n {
        let s = csc(l, ty, c)
        nl(g)
        w(g, "var t")
        wd(g, t as u64)
        w(g, "_")
        wd(g, c as u64)
        w(g, ": ")
        wtype(g, s, false)
        w(g, " = ")
        wtype(g, s, false)
        w(g, if s == Scalar.F32 { ".splat(0.0)" } else { ".splat(0)" })
    }
    for lane in 0..LANES {
        nl(g)
        w(g, "if ex_.lane(")
        wd(g, lane as u64)
        w(g, ") != 0 {")
        g.ind += 1
        nl(g)
        w(g, "let e = b")
        wd(g, k as u64)
        w(g, "[")
        wcomp(g, iv, 0)
        w(g, ".lane(")
        wd(g, lane as u64)
        w(g, ") as usize]")
        for c in 0..n {
            var p = Path { p: [], lane: -1 }
            cpath(l, ty, c, &mut p)
            nl(g)
            w(g, "t")
            wd(g, t as u64)
            w(g, "_")
            wd(g, c as u64)
            w(g, " = t")
            wd(g, t as u64)
            w(g, "_")
            wd(g, c as u64)
            w(g, ".with_lane(")
            wd(g, lane as u64)
            w(g, ", ")
            wread(g, csc(l, ty, c), "e", &p)
            w(g, ")")
        }
        g.ind -= 1
        nl(g)
        w(g, "}")
    }
    V { pre: b't', id: t, first: 0, n: n, uni: false, ty: ty }
}

#[comptime]
fn dec(v: u64) -> [u8; ..20] {
    var d: [u8; ..20] = []
    var x = v
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var r: [u8; ..20] = []
    var i = d.len()
    while i > 0 {
        i -= 1
        r.push(d[i])
    }
    r
}

// ---- stores ------------------------------------------------------------------------

// The place pl given the value x: a local's components (masked where not
// every lane runs), or a storage element's, per running lane.
#[comptime]
fn store(g: &mut G, l: &Lanes, pl: u16, x: V) {
    // a storage element, or a part of one: the binding, the index, and the
    // components of the element the place covers
    var at: u32 = 0
    var p = pl
    match l.exprs[p as usize].e {
        E.Swizzle(b, _, _) => { p = b }   // its lanes: store_storage's
        _ => {}
    }
    loop {
        match l.exprs[p as usize].e {
            E.Field(b, f) => {
                at += field_at(l, l.exprs[b as usize].ty, f)
                p = b
            }
            E.Index(b, i) => {
                match l.exprs[b as usize].e {
                    E.Bind(k) => {
                        store_storage(g, l, k as u32, l.exprs[p as usize].ty, i, pl, at, x)
                        return
                    }
                    _ => {}
                }
                break
            }
            _ => break,
        }
    }
    store_local(g, l, pl, x)
}

// A storage element's components at..at + x.n written, per running lane:
// the element read, its components changed, the element written back.
#[comptime]
fn store_storage(g: &mut G, l: &Lanes, k: u32, ety: u16, i: u16, pl: u16, at0: u32, x0: V) {
    let iv = gen_e(g, l, i)
    // a swizzle of a vector of the element: its lanes' components
    var lanes: [u32; ..64] = []
    var at = at0
    match l.exprs[pl as usize].e {
        E.Swizzle(b, n, sel) => {
            var ba: u32 = 0
            var q = b
            loop {
                match l.exprs[q as usize].e {
                    E.Field(bb, f) => {
                        ba += field_at(l, l.exprs[bb as usize].ty, f)
                        q = bb
                    }
                    _ => break,
                }
            }
            for j in 0..n {
                lanes.push(ba + ((sel >> (2 * j)) & 3) as u32)
            }
        }
        _ => {
            for c in 0..x0.n {
                lanes.push(at + c)
            }
        }
    }
    let x = to_var_if(g, l, x0, !iv.uni)
    let once = iv.uni && x.uni   // one element, one value: written once
    for lane in 0..LANES {
        nl(g)
        if once {
            w(g, "if ")
            wp(g)
            w(g, "rt.any(ex_) {")
        } else {
            w(g, "if ex_.lane(")
            wd(g, lane as u64)
            w(g, ") != 0 {")
        }
        g.ind += 1
        nl(g)
        w(g, "let i = ")
        wcomp(g, iv, 0)
        if !iv.uni {
            w(g, ".lane(")
            wd(g, lane as u64)
            w(g, ")")
        }
        w(g, " as usize")
        nl(g)
        w(g, "var e = b")
        wd(g, k as u64)
        w(g, "[i]")
        for j in 0..lanes.len() {
            let c = lanes[j]
            var p = Path { p: [], lane: -1 }
            cpath(l, ety, c, &mut p)
            let s = csc(l, ety, c)
            // the component's value in this lane, as the struct's type
            var val: [u8; ..64] = []
            val.push(x.pre)
            for ch in &dec(x.id as u64) {
                val.push(ch)
            }
            val.push(b'_')
            for ch in &dec((x.first + j as u32) as u64) {
                val.push(ch)
            }
            if !x.uni {
                for ch in ".lane(" {
                    val.push(ch)
                }
                val.push(b'0' + lane as u8)
                val.push(b')')
            }
            nl(g)
            w(g, "e")
            w(g, &p.p)
            w(g, " = ")
            if p.lane >= 0 {
                w(g, "e")
                w(g, &p.p)
                w(g, ".with_lane(")
                wd(g, p.lane as u64)
                w(g, ", ")
                wto_mote(g, s, &val)
                w(g, ")")
            } else {
                wto_mote(g, s, &val)
            }
        }
        nl(g)
        w(g, "b")
        wd(g, k as u64)
        w(g, "[i] = e")
        g.ind -= 1
        nl(g)
        w(g, "}")
        if once {
            break
        }
    }
}

#[comptime]
fn to_var_if(g: &mut G, l: &Lanes, x: V, yes: bool) -> V {
    if yes { to_var(g, l, x) } else { x }
}

// A local's place: its components, under the mask of the running lanes
// when not every lane runs.
#[comptime]
fn store_local(g: &mut G, l: &Lanes, pl: u16, x0: V) {
    let k = place_local(l, pl)
    if k == NONE {
        return
    }
    let u = g.uni[k as usize]
    let lty = l.locals[k as usize].ty
    // the components the place covers: a field's, a swizzle's lanes, an
    // element's (a constant index), or for a varying index every element
    // under the index's mask
    var comps: [u32; ..256] = []
    g.dyn_e = NONE
    g.dyn_n = 0
    if !place_comps(g, l, pl, &mut comps) {
        return
    }
    let dyn_e = g.dyn_e
    let dyn_n = g.dyn_n
    let x = if u { x0 } else { to_var(g, l, x0) }
    let masked = !u && g.div > 0
    var di = V { pre: b't', id: 0, first: 0, n: 0, uni: true, ty: 0 }
    if dyn_e != NONE {
        di = gen_e(g, l, dyn_e)
        if !u {
            di = to_var(g, l, di)
        }
    }
    let total = ncomp(l, lty)
    let count = if dyn_e != NONE { (comps.len() as u32) / dyn_n } else { 1 }
    // the running lanes as the mask of each lane type the components
    // have, made once for the statement: mN_f, mN_i, mN_u
    let mk = new_tmp(g)
    if masked && dyn_e == NONE {
        var have: [u8; ..3] = []
        for j in 0..comps.len() {
            let s = csc(l, lty, comps[j])
            let ch = if s == Scalar.F32 { b'f' } else if s == Scalar.I32 || is_q(s) { b'i' } else { b'u' }
            var seen = false
            for h in &have {
                seen = seen || h == ch
            }
            if !seen {
                have.push(ch)
                nl(g)
                w(g, "let m")
                wd(g, mk as u64)
                w(g, "_")
                wc(g, ch)
                w(g, " = ")
                wmask_bits(g, s, "ex_")
            }
        }
    }
    for j in 0..comps.len() {
        let c = comps[j]
        let xc = (j as u32) % (if dyn_e != NONE { dyn_n } else { 1000000 })
        let s = csc(l, lty, c)
        var mb: u32 = 0
        if dyn_e != NONE && !u {
            mb = new_tmp(g)
            nl(g)
            w(g, "let m")
            wd(g, mb as u64)
            w(g, " = ")
            if masked {
                w(g, "ex_ & ")
            }
            w(g, "(")
            wcomp(g, di, 0)
            w(g, " == ")
            wtype(g, csc(l, di.ty, 0), false)
            w(g, ".splat(")
            wd(g, ((j as u32) / dyn_n) as u64)
            w(g, ")).bits()")
        }
        nl(g)
        w(g, "v")
        wd(g, k as u64)
        w(g, "_")
        wd(g, c as u64)
        w(g, " = ")
        if dyn_e != NONE {
            let elem = (j as u32) / dyn_n
            if u {
                w(g, "if ")
                wcomp(g, di, 0)
                w(g, " == ")
                wd(g, elem as u64)
                w(g, " { ")
                wcomp(g, x, xc)
                w(g, " } else { v")
                wd(g, k as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, " }")
            } else {
                wmask_m(g, s, mb)
                w(g, ".select(")
                wcomp(g, x, xc)
                w(g, ", v")
                wd(g, k as u64)
                w(g, "_")
                wd(g, c as u64)
                w(g, ")")
            }
        } else if masked {
            w(g, "m")
            wd(g, mk as u64)
            w(g, if s == Scalar.F32 { "_f" } else if s == Scalar.I32 || is_q(s) { "_i" } else { "_u" })
            w(g, ".select(")
            wcomp(g, x, j as u32)
            w(g, ", v")
            wd(g, k as u64)
            w(g, "_")
            wd(g, c as u64)
            w(g, ")")
        } else {
            wcomp(g, x, j as u32)
        }
    }
    let _ = total
    let _ = count
}

// The components of a local a place covers. A constant index picks an
// element; a varying or uniform one (dyn_e) covers every element, each of
// dyn_n components.
#[comptime]
fn place_comps(g: &mut G, l: &Lanes, pl: u16, comps: &mut [u32; ..256]) -> bool {
    match l.exprs[pl as usize].e {
        E.Local(k) => {
            for c in 0..ncomp(l, l.locals[k as usize].ty) {
                comps.push(c)
            }
            true
        }
        E.Field(b, f) => {
            var inner: [u32; ..256] = []
            if !place_comps(g, l, b, &mut inner) {
                return false
            }
            let at = field_at(l, l.exprs[b as usize].ty, f)
            let n = ncomp(l, l.exprs[pl as usize].ty)
            let bn = ncomp(l, l.exprs[b as usize].ty)
            // every element (a dynamic index) or the one: field components of each
            var e: u32 = 0
            while e * bn < inner.len() as u32 {
                for c in 0..n {
                    comps.push(inner[(e * bn + at + c) as usize])
                }
                e += 1
            }
            if g.dyn_e != NONE {
                g.dyn_n = n
            }
            true
        }
        E.Swizzle(b, n, sel) => {
            var inner: [u32; ..256] = []
            if !place_comps(g, l, b, &mut inner) {
                return false
            }
            let bn = ncomp(l, l.exprs[b as usize].ty)
            var e: u32 = 0
            while e * bn < inner.len() as u32 {
                for j in 0..n {
                    comps.push(inner[(e * bn + ((sel >> (2 * j)) & 3) as u32) as usize])
                }
                e += 1
            }
            if g.dyn_e != NONE {
                g.dyn_n = n as u32
            }
            true
        }
        E.Index(b, i) => {
            var inner: [u32; ..256] = []
            if !place_comps(g, l, b, &mut inner) {
                return false
            }
            let n = ncomp(l, l.exprs[pl as usize].ty)
            match l.exprs[i as usize].e {
                E.Lit(k) => {
                    let at = (l.lits[k as usize].bits as u32) * n
                    for c in 0..n {
                        comps.push(inner[(at + c) as usize])
                    }
                }
                _ => {
                    // every element, under the index's test
                    for c in 0..inner.len() {
                        comps.push(inner[c])
                    }
                    g.dyn_e = i
                    g.dyn_n = n
                }
            }
            true
        }
        _ => false,
    }
}

// ---- operators -------------------------------------------------------------------

#[comptime]
fn wop(g: &mut G, op: Bin, s: Scalar) {
    let fl = s == Scalar.F32
    w(g, match op {
        Bin.Add => if fl { " + " } else { " +% " },
        Bin.Sub => if fl { " - " } else { " -% " },
        Bin.Mul => if fl { " * " } else { " *% " },
        Bin.Div => " / ",
        Bin.And => " & ",
        Bin.Or => " | ",
        Bin.Xor => " ^ ",
        Bin.Shl => " << ",
        Bin.Shr => " >> ",
        Bin.Eq => " == ",
        Bin.Ne => " != ",
        Bin.Lt => " < ",
        Bin.Le => " <= ",
        Bin.Gt => " > ",
        Bin.Ge => " >= ",
        Bin.LAnd => " && ",
        Bin.LOr => " || ",
        Bin.Rem => " % ",
    })
}

// a op b, typed rt (docs/shader.md §7.4, §12.2).
#[comptime]
fn binop(g: &mut G, l: &Lanes, op: Bin, a0: V, b0: V, rt: u16) -> V {
    let sa = csc(l, a0.ty, 0)
    // matrices: their own products
    match l.types[a0.ty as usize].t {
        T.Mat(n, m) => {
            if op == Bin.Mul {
                return matmul(g, l, a0, b0, rt)
            }
        }
        _ => {}
    }
    let u = a0.uni && b0.uni
    let a = if u { a0 } else { to_var(g, l, a0) }
    let b = if u { b0 } else { to_var(g, l, b0) }
    let t = new_tmp(g)
    let n = ncomp(l, rt)
    let cmp = op == Bin.Eq || op == Bin.Ne || op == Bin.Lt || op == Bin.Le || op == Bin.Gt || op == Bin.Ge
    for c in 0..n {
        let s = csc(l, a.ty, c)
        wlet(g, l, t, c, rt, u)
        if op == Bin.LAnd || op == Bin.LOr {
            wcomp(g, a, c)
            w(g, if u { if op == Bin.LAnd { " && " } else { " || " } } else { if op == Bin.LAnd { " & " } else { " | " } })
            wcomp(g, b, c)
            continue
        }
        if cmp {
            if !u {
                w(g, "(")
            }
            wcomp(g, a, c)
            wop(g, op, s)
            wcomp(g, b, c)
            if !u {
                w(g, ").bits()")
            }
            continue
        }
        if op == Bin.Div || op == Bin.Rem {
            if s == Scalar.F32 {
                wcomp(g, a, c)
                w(g, " / ")
                wcomp(g, b, c)
            } else {
                divide(g, op, s, a, b, c, u)
            }
            continue
        }
        if op == Bin.Shl || op == Bin.Shr {
            shift(g, l, op, s, a, b, c, u)
            continue
        }
        if is_q(s) && op == Bin.Mul {
            qmul(g, s, a, b, c, u)
            continue
        }
        if is_q(s) && qbits(s) == 16 && (op == Bin.Add || op == Bin.Sub) {
            w(g, "((")
            wcomp(g, a, c)
            wop(g, op, s)
            wcomp(g, b, c)
            w(g, ") << 16) >> 16")
            continue
        }
        wcomp(g, a, c)
        wop(g, op, s)
        wcomp(g, b, c)
    }
    let _ = sa
    V { pre: b't', id: t, first: 0, n: n, uni: u, ty: rt }
}

// Integer / and %: per lane, 0 for a zero divisor, wrapping (docs/shader.md §7.1).
#[comptime]
fn divide(g: &mut G, op: Bin, s: Scalar, a: V, b: V, c: u32, u: bool) {
    if u {
        wdiv1(g, op, s, a, b, c, false, 0)
        return
    }
    wtype(g, s, false)
    w(g, ".from([")
    for lane in 0..LANES {
        if lane > 0 {
            w(g, ", ")
        }
        wdiv1(g, op, s, a, b, c, true, lane)
    }
    w(g, "])")
}

#[comptime]
fn wlane(g: &mut G, v: V, c: u32, lane_of: bool, lane: u32) {
    wcomp(g, v, c)
    if lane_of {
        w(g, ".lane(")
        wd(g, lane as u64)
        w(g, ")")
    }
}

#[comptime]
fn wdiv1(g: &mut G, op: Bin, s: Scalar, a: V, b: V, c: u32, lo: bool, lane: u32) {
    w(g, "if ")
    wlane(g, b, c, lo, lane)
    w(g, " == 0 { 0 }")
    if s != Scalar.U32 {
        w(g, " else if ")
        wlane(g, b, c, lo, lane)
        w(g, if op == Bin.Div { " == -1 { 0 -% " } else { " == -1 { 0" })
        if op == Bin.Div {
            wlane(g, a, c, lo, lane)
        }
        w(g, " }")
    }
    w(g, " else { ")
    if is_q(s) && op == Bin.Div {
        // (a << F) / b, in 64 bits
        w(g, "(((")
        wlane(g, a, c, lo, lane)
        w(g, " as i64) << ")
        wd(g, qfrac(s) as u64)
        w(g, ") / (")
        wlane(g, b, c, lo, lane)
        w(g, " as i64)) as i32")
    } else {
        wlane(g, a, c, lo, lane)
        w(g, if op == Bin.Div { " / " } else { " % " })
        wlane(g, b, c, lo, lane)
    }
    w(g, " }")
}

// << and >>: the count taken modulo 32; a varying count lane by lane.
#[comptime]
fn shift(g: &mut G, l: &Lanes, op: Bin, s: Scalar, a: V, b: V, c: u32, u: bool) {
    let bs = csc(l, b.ty, c)
    if b.uni || u {
        let bu = b.uni
        if !bu {
            return
        }
        wcomp(g, a, c)
        w(g, if op == Bin.Shl { " << (" } else { " >> (" })
        wcomp(g, b, if b.n > 1 { c } else { 0 })
        w(g, if bs == Scalar.I32 { " & 31) as u32" } else { " & 31)" })
        return
    }
    wtype(g, s, false)
    w(g, ".from([")
    for lane in 0..LANES {
        if lane > 0 {
            w(g, ", ")
        }
        wlane(g, a, c, true, lane)
        w(g, if op == Bin.Shl { " << (" } else { " >> (" })
        wlane(g, b, c, true, lane)
        w(g, if bs == Scalar.I32 { " & 31) as u32" } else { " & 31)" })
    }
    w(g, "])")
}

// q * q: (a × b) >> F, wrapped to the q's bits.
#[comptime]
fn qmul(g: &mut G, s: Scalar, a: V, b: V, c: u32, u: bool) {
    let f = qfrac(s)
    if qbits(s) == 16 {
        w(g, "(((")
        wcomp(g, a, c)
        w(g, " *% ")
        wcomp(g, b, c)
        w(g, ") >> ")
        wd(g, f as u64)
        w(g, ") << 16) >> 16")
        return
    }
    // 32 bits: the product in 64
    if u {
        w(g, "(((")
        wcomp(g, a, c)
        w(g, " as i64) * (")
        wcomp(g, b, c)
        w(g, " as i64)) >> ")
        wd(g, f as u64)
        w(g, ") as i32")
        return
    }
    wtype(g, s, false)
    w(g, ".from([")
    for lane in 0..LANES {
        if lane > 0 {
            w(g, ", ")
        }
        w(g, "(((")
        wlane(g, a, c, true, lane)
        w(g, " as i64) * (")
        wlane(g, b, c, true, lane)
        w(g, " as i64)) >> ")
        wd(g, f as u64)
        w(g, ") as i32")
    }
    w(g, "])")
}

// Matrix products: mat × vec, mat × mat, mat × f32 (column-major).
#[comptime]
fn matmul(g: &mut G, l: &Lanes, a0: V, b0: V, rt: u16) -> V {
    let u = a0.uni && b0.uni
    let a = if u { a0 } else { to_var(g, l, a0) }
    let b = if u { b0 } else { to_var(g, l, b0) }
    var n: u32 = 0
    var m: u32 = 0
    match l.types[a.ty as usize].t {
        T.Mat(cn, cm) => {
            n = cn as u32
            m = cm as u32
        }
        _ => {}
    }
    let t = new_tmp(g)
    match l.types[b.ty as usize].t {
        T.Scalar(_) => {
            for c in 0..(n * m) {
                wlet(g, l, t, c, rt, u)
                wcomp(g, a, c)
                w(g, " * ")
                wcomp(g, b, 0)
            }
            return V { pre: b't', id: t, first: 0, n: n * m, uni: u, ty: rt }
        }
        _ => {}
    }
    // result column j, row r: sum over k of a[k][r] * b[j][k] (b a vector: one column)
    let bcols = ncomp(l, b.ty) / n
    var c: u32 = 0
    for j in 0..bcols {
        for r in 0..m {
            wlet(g, l, t, c, rt, u)
            for k in 0..n {
                if k > 0 {
                    w(g, " + ")
                }
                wcomp(g, a, k * m + r)
                w(g, " * ")
                wcomp(g, b, j * n + k)
            }
            c += 1
        }
    }
    V { pre: b't', id: t, first: 0, n: c, uni: u, ty: rt }
}

#[comptime]
fn unop(g: &mut G, l: &Lanes, op: Un, v: V, rt: u16) -> V {
    let t = new_tmp(g)
    for c in 0..v.n {
        let s = csc(l, v.ty, c)
        wlet(g, l, t, c, rt, v.uni)
        match op {
            Un.Neg => {
                if s == Scalar.F32 {
                    w(g, "-")
                    wcomp(g, v, c)
                } else if v.uni {
                    w(g, "0 -% ")
                    wcomp(g, v, c)
                } else {
                    wtype(g, s, false)
                    w(g, ".splat(0) -% ")
                    wcomp(g, v, c)
                }
                if is_q(s) && qbits(s) == 16 {
                    // (written as: the value, then wrapped)
                }
            }
            Un.Not => {
                w(g, if v.uni { "!" } else { "~" })
                wcomp(g, v, c)
            }
            Un.Inv => {
                w(g, "~")
                wcomp(g, v, c)
            }
        }
    }
    let r = V { pre: b't', id: t, first: 0, n: v.n, uni: v.uni, ty: rt }
    if op == Un.Neg && is_q(csc(l, v.ty, 0)) && qbits(csc(l, v.ty, 0)) == 16 {
        return wrap16(g, l, r)
    }
    r
}

// A q<…> of 16 bits wrapped to them after an operation that may leave them.
#[comptime]
fn wrap16(g: &mut G, l: &Lanes, v: V) -> V {
    let t = new_tmp(g)
    for c in 0..v.n {
        wlet(g, l, t, c, v.ty, v.uni)
        w(g, "(")
        wcomp(g, v, c)
        w(g, " << 16) >> 16")
    }
    V { pre: b't', id: t, first: 0, n: v.n, uni: v.uni, ty: v.ty }
}

// e as T: lane by lane (f32 to an integer toward zero, saturating; NaN 0).
#[comptime]
fn convert(g: &mut G, l: &Lanes, v: V, rt: u16) -> V {
    let t = new_tmp(g)
    for c in 0..v.n {
        let src = csc(l, v.ty, c)
        let to = csc(l, rt, c)
        wlet(g, l, t, c, rt, v.uni)
        if v.uni {
            wconv1(g, v, c, false, 0, src, to)
            continue
        }
        wtype(g, to, false)
        w(g, ".from([")
        for lane in 0..LANES {
            if lane > 0 {
                w(g, ", ")
            }
            wconv1(g, v, c, true, lane, src, to)
        }
        w(g, "])")
    }
    V { pre: b't', id: t, first: 0, n: v.n, uni: v.uni, ty: rt }
}

// One conversion: between f32 and the integers by Mote's `as`; a q's raw
// value scaled by 2^F (docs/shader.md §7.4).
#[comptime]
fn wconv1(g: &mut G, v: V, c: u32, lo: bool, lane: u32, src: Scalar, to: Scalar) {
    let fq = is_q(src)
    let tq = is_q(to)
    if fq && tq {
        // q to q: the fraction's bits moved, then wrapped
        let ff = qfrac(src)
        let tf = qfrac(to)
        w(g, "((((")
        wlane(g, v, c, lo, lane)
        if tf >= ff {
            w(g, ") << ")
            wd(g, (tf - ff) as u64)
        } else {
            w(g, ") >> ")
            wd(g, (ff - tf) as u64)
        }
        wwrap_tail(g, qbits(to))
        return
    }
    if fq {
        // q to f32: raw / 2^F; to an integer: raw >> F
        w(g, "(")
        if to == Scalar.F32 {
            w(g, "(")
            wlane(g, v, c, lo, lane)
            w(g, " as f32) / ")
            wd(g, 1 << (qfrac(src) as u64))
            w(g, ".0")
        } else {
            w(g, "(")
            wlane(g, v, c, lo, lane)
            w(g, " >> ")
            wd(g, qfrac(src) as u64)
            w(g, if to == Scalar.U32 { ") as u32" } else { ")" })
        }
        w(g, ")")
        return
    }
    if tq {
        // f32 to q: x * 2^F toward zero; an integer: x << F; then wrapped
        w(g, "((((")
        if src == Scalar.F32 {
            w(g, "(")
            wlane(g, v, c, lo, lane)
            w(g, " * ")
            wd(g, 1 << (qfrac(to) as u64))
            w(g, ".0) as i32")
        } else {
            w(g, "(")
            wlane(g, v, c, lo, lane)
            w(g, " as i32) << ")
            wd(g, qfrac(to) as u64)
        }
        wwrap_tail(g, qbits(to))
        return
    }
    w(g, "(")
    wlane(g, v, c, lo, lane)
    w(g, " as ")
    w(g, match to {
        Scalar.F32 => "f32",
        Scalar.I32 => "i32",
        _ => "u32",
    })
    w(g, ")")
}

// Closes a q conversion's "((((x …": wrapped to `bits` bits (none for 32).
#[comptime]
fn wwrap_tail(g: &mut G, bits: u32) {
    if bits == 16 {
        w(g, ") << 16) >> 16)")
    } else {
        w(g, ")))")
    }
}

// ---- intrinsics ---------------------------------------------------------------------

#[comptime]
fn gen_call(g: &mut G, l: &Lanes, op: Intr, r: Range, rt: u16) -> V {
    var vs: [V; ..8] = []
    var u = true
    for j in 0..r.len {
        let a = l.args[(r.first + j) as usize]
        if op == Intr.AtomicAdd && j == 0 {
            vs.push(V { pre: b't', id: 0, first: 0, n: 0, uni: true, ty: 0 })
            continue
        }
        let v = gen_e(g, l, a)
        u = u && v.uni
        vs.push(v)
    }
    match op {
        Intr.Barrier => return V { pre: b't', id: 0, first: 0, n: 0, uni: true, ty: rt },
        Intr.AtomicAdd => return atomic(g, l, l.args[r.first as usize], vs[1], rt),
        Intr.SubgroupSum => return subgroup(g, l, vs[0], rt),
        _ => {}
    }
    if !u {
        for j in 0..vs.len() {
            vs[j] = to_var(g, l, vs[j])
        }
    }
    let t = new_tmp(g)
    let a = vs[0]
    let n = ncomp(l, rt)
    match op {
        Intr.Dot | Intr.Length => {
            let sq = op == Intr.Length
            let b = if sq { a } else { vs[1] }
            let sum = if sq { new_tmp(g) } else { t }
            wlet(g, l, sum, 0, rt, u)
            for c in 0..a.n {
                if c > 0 {
                    w(g, " + ")
                }
                wcomp(g, a, c)
                w(g, " * ")
                wcomp(g, b, c)
            }
            if sq {
                wlet(g, l, t, 0, rt, u)
                wmath(g, "sqrt", u, &cname(V { pre: b't', id: sum, first: 0, n: 1, uni: u, ty: rt }, 0))
            }
        }
        Intr.Cross => {
            let b = vs[1]
            for c in 0..3 {
                let i = (c + 1) % 3
                let j = (c + 2) % 3
                wlet(g, l, t, c, rt, u)
                wcomp(g, a, i)
                w(g, " * ")
                wcomp(g, b, j)
                w(g, " - ")
                wcomp(g, a, j)
                w(g, " * ")
                wcomp(g, b, i)
            }
        }
        Intr.Normalize => {
            let sum = new_tmp(g)
            nl(g)
            w(g, "let t")
            wd(g, sum as u64)
            w(g, "_0: ")
            wtype(g, Scalar.F32, u)
            w(g, " = ")
            for c in 0..a.n {
                if c > 0 {
                    w(g, " + ")
                }
                wcomp(g, a, c)
                w(g, " * ")
                wcomp(g, a, c)
            }
            let len = new_tmp(g)
            nl(g)
            w(g, "let t")
            wd(g, len as u64)
            w(g, "_0: ")
            wtype(g, Scalar.F32, u)
            w(g, " = ")
            wmath(g, "sqrt", u, &cname(V { pre: b't', id: sum, first: 0, n: 1, uni: u, ty: rt }, 0))
            for c in 0..n {
                wlet(g, l, t, c, rt, u)
                wcomp(g, a, c)
                w(g, " / t")
                wd(g, len as u64)
                w(g, "_0")
            }
        }
        Intr.Mix => {
            for c in 0..n {
                wlet(g, l, t, c, rt, u)
                wcomp(g, a, c)
                w(g, " + (")
                wcomp(g, vs[1], c)
                w(g, " - ")
                wcomp(g, a, c)
                w(g, ") * ")
                wcomp(g, vs[2], c)
            }
        }
        Intr.Sin | Intr.Cos | Intr.Sqrt | Intr.Floor => {
            let f = match op {
                Intr.Sin => "sin",
                Intr.Cos => "cos",
                Intr.Sqrt => "sqrt",
                _ => "floor",
            }
            for c in 0..n {
                wlet(g, l, t, c, rt, u)
                wmath(g, f, u, &cname(a, c))
            }
        }
        Intr.Abs => {
            for c in 0..n {
                let s = csc(l, rt, c)
                var mb: u32 = 0
                if !u {
                    mb = new_tmp(g)
                    nl(g)
                    w(g, "let m")
                    wd(g, mb as u64)
                    w(g, " = (")
                    wcomp(g, a, c)
                    w(g, " < ")
                    wtype(g, s, false)
                    w(g, if s == Scalar.F32 { ".splat(0.0)).bits()" } else { ".splat(0)).bits()" })
                }
                wlet(g, l, t, c, rt, u)
                if u {
                    w(g, "if ")
                    wcomp(g, a, c)
                    w(g, if s == Scalar.F32 { " < 0.0 { -" } else { " < 0 { 0 -% " })
                    wcomp(g, a, c)
                    w(g, " } else { ")
                    wcomp(g, a, c)
                    w(g, " }")
                } else {
                    wmask_m(g, s, mb)
                    w(g, ".select(")
                    if s == Scalar.F32 {
                        w(g, "-")
                    } else {
                        wtype(g, s, false)
                        w(g, ".splat(0) -% ")
                    }
                    wcomp(g, a, c)
                    w(g, ", ")
                    wcomp(g, a, c)
                    w(g, ")")
                }
            }
        }
        Intr.Min | Intr.Max | Intr.Clamp => {
            for c in 0..n {
                let s = csc(l, rt, c)
                if !u {
                    // lanes: the same selects as a scalar's, a < b ? a : b,
                    // so that a NaN goes as the GPU engines take it (a
                    // vector's min and max are NEON's or SSE's, whose NaN
                    // differ: test/gpu/lanes)
                    vminmax(g, l, s, op, a, &vs, c, t, rt)
                    continue
                }
                wlet(g, l, t, c, rt, u)
                if op == Intr.Clamp {
                    wminmax(g, s, u, false, a, vs[2], c, Some(vs[1]))
                } else {
                    wminmax(g, s, u, op == Intr.Max, a, vs[1], c, None)
                }
            }
        }
        _ => {}
    }
    V { pre: b't', id: t, first: 0, n: n, uni: u, ty: rt }
}

// min, max, clamp of varying lanes, component c into tT_c: each a compare
// and a select, a < b ? a : b (> for max), clamp min(max(x, lo), hi).
#[comptime]
fn vminmax(g: &mut G, l: &Lanes, s: Scalar, op: Intr, a: V, vs: &[V], c: u32, t: u32, rt: u16) {
    let m = new_tmp(g)
    nl(g)
    w(g, "let m")
    wd(g, m as u64)
    w(g, " = (")
    wcomp(g, a, c)
    w(g, if op == Intr.Min { " < " } else { " > " })
    wcomp(g, vs[1], c)
    w(g, ").bits()")
    if op != Intr.Clamp {
        wlet(g, l, t, c, rt, false)
        wmask_m(g, s, m)
        w(g, ".select(")
        wcomp(g, a, c)
        w(g, ", ")
        wcomp(g, vs[1], c)
        w(g, ")")
        return
    }
    // clamp: x = a > lo ? a : lo, then x < hi ? x : hi
    let x = new_tmp(g)
    nl(g)
    w(g, "let x")
    wd(g, x as u64)
    w(g, ": ")
    wtype(g, s, false)
    w(g, " = ")
    wmask_m(g, s, m)
    w(g, ".select(")
    wcomp(g, a, c)
    w(g, ", ")
    wcomp(g, vs[1], c)
    w(g, ")")
    let m2 = new_tmp(g)
    nl(g)
    w(g, "let m")
    wd(g, m2 as u64)
    w(g, " = (x")
    wd(g, x as u64)
    w(g, " < ")
    wcomp(g, vs[2], c)
    w(g, ").bits()")
    wlet(g, l, t, c, rt, false)
    wmask_m(g, s, m2)
    w(g, ".select(x")
    wd(g, x as u64)
    w(g, ", ")
    wcomp(g, vs[2], c)
    w(g, ")")
}

// min or max of a and b (clamp: min(max(a, lo), b)).
#[comptime]
fn wminmax(g: &mut G, s: Scalar, u: bool, max: bool, a: V, b: V, c: u32, lo: Option<V>) {
    if u {
        // scalars: a < b ? a : b
        w(g, "{ let x = ")
        match lo {
            Some(lv) => {
                w(g, "if ")
                wcomp(g, a, c)
                w(g, " > ")
                wcomp(g, lv, c)
                w(g, " { ")
                wcomp(g, a, c)
                w(g, " } else { ")
                wcomp(g, lv, c)
                w(g, " }")
            }
            None => wcomp(g, a, c),
        }
        w(g, "; if x ")
        w(g, if max { ">" } else { "<" })
        w(g, " ")
        wcomp(g, b, c)
        w(g, " { x } else { ")
        wcomp(g, b, c)
        w(g, " } }")
        return
    }
    match lo {
        Some(lv) => {
            wcomp(g, a, c)
            w(g, ".max(")
            wcomp(g, lv, c)
            w(g, ").min(")
            wcomp(g, b, c)
            w(g, ")")
        }
        None => {
            wcomp(g, a, c)
            w(g, if max { ".max(" } else { ".min(" })
            wcomp(g, b, c)
            w(g, ")")
        }
    }
    let _ = s
}

// A math function of the engine's runtime on the components' text x:
// scalar, or lane by lane into a vector (a runtime function returns no
// vector: a value of the IR, docs/simd.md §4.3, built where it is used).
#[comptime]
fn wmath(g: &mut G, f: &[u8], u: bool, x: &[u8]) {
    if u {
        wp(g)
        w(g, "rt.")
        w(g, f)
        w(g, "1(")
        w(g, x)
        w(g, ")")
        return
    }
    wp(g)
    w(g, "F.from([")
    for k in 0..LANES {
        if k > 0 {
            w(g, ", ")
        }
        wp(g)
        w(g, "rt.")
        w(g, f)
        w(g, "1(")
        w(g, x)
        w(g, ".lane(")
        wd(g, k as u64)
        w(g, "))")
    }
    w(g, "])")
}

// Component c of v's name, as text.
#[comptime]
fn cname(v: V, c: u32) -> [u8; ..32] {
    var n: [u8; ..32] = []
    n.push(v.pre)
    for ch in &dec(v.id as u64) {
        n.push(ch)
    }
    n.push(b'_')
    for ch in &dec((v.first + c) as u64) {
        n.push(ch)
    }
    n
}

// atomic_add(place, v): lane by lane in lane order, the old value read and
// the sum written (docs/shader.md §12.2).
#[comptime]
fn atomic(g: &mut G, l: &Lanes, pl: u16, v0: V, rt: u16) -> V {
    // the place: b[i] and the field path within the element
    var at: u32 = 0
    var p = pl
    var k: u32 = 0
    var idx = NONE
    var ety: u16 = 0
    loop {
        match l.exprs[p as usize].e {
            E.Field(b, f) => {
                at += field_at(l, l.exprs[b as usize].ty, f)
                p = b
            }
            E.Index(b, i) => {
                match l.exprs[b as usize].e {
                    E.Bind(kk) => {
                        k = kk as u32
                        idx = i
                        ety = l.exprs[p as usize].ty
                    }
                    _ => {}
                }
                break
            }
            _ => break,
        }
    }
    let iv = gen_e(g, l, idx)
    let s = csc(l, rt, 0)
    var path = Path { p: [], lane: -1 }
    cpath(l, ety, at, &mut path)
    let t = new_tmp(g)
    nl(g)
    w(g, "var t")
    wd(g, t as u64)
    w(g, "_0: ")
    wtype(g, s, false)
    w(g, " = ")
    wtype(g, s, false)
    w(g, ".splat(0)")
    for lane in 0..LANES {
        nl(g)
        w(g, "if ex_.lane(")
        wd(g, lane as u64)
        w(g, ") != 0 {")
        g.ind += 1
        nl(g)
        w(g, "let i = ")
        wlane(g, iv, 0, !iv.uni, lane)
        w(g, " as usize")
        nl(g)
        w(g, "let old = b")
        wd(g, k as u64)
        w(g, "[i]")
        w(g, &path.p)
        nl(g)
        w(g, "b")
        wd(g, k as u64)
        w(g, "[i]")
        w(g, &path.p)
        w(g, " = old +% ")
        wlane(g, v0, 0, !v0.uni, lane)
        nl(g)
        w(g, "t")
        wd(g, t as u64)
        w(g, "_0 = t")
        wd(g, t as u64)
        w(g, "_0.with_lane(")
        wd(g, lane as u64)
        w(g, ", old)")
        g.ind -= 1
        nl(g)
        w(g, "}")
    }
    V { pre: b't', id: t, first: 0, n: 1, uni: false, ty: rt }
}

// subgroup_sum(x): over the running lanes of the pass, in lane order.
#[comptime]
fn subgroup(g: &mut G, l: &Lanes, v0: V, rt: u16) -> V {
    let s = csc(l, rt, 0)
    let v = to_var(g, l, v0)
    let sum = new_tmp(g)
    nl(g)
    w(g, "var t")
    wd(g, sum as u64)
    w(g, "_0: ")
    wtype(g, s, true)
    w(g, if s == Scalar.F32 { " = 0.0" } else { " = 0" })
    for lane in 0..LANES {
        nl(g)
        w(g, "if ex_.lane(")
        wd(g, lane as u64)
        w(g, ") != 0 { t")
        wd(g, sum as u64)
        w(g, "_0 = t")
        wd(g, sum as u64)
        w(g, if s == Scalar.F32 { "_0 + " } else { "_0 +% " })
        wlane(g, v, 0, true, lane)
        w(g, " }")
    }
    let r = V { pre: b't', id: sum, first: 0, n: 1, uni: true, ty: rt }
    to_var(g, l, r)
}
