// The lane AST to Metal Shading Language (docs/gpu.md §10.2): one MSL
// source per shader, every stage a function of it (`kernel`, `vertex`,
// `fragment`, named mote_STAGE), which the OS compiles at load
// (newLibraryWithSource) with fast math off. Everything is #[comptime].
//
// A lane computes what the CPU-lanes engine computes, bit for bit
// (docs/shader.md §7.1, §12.4), so the source leaves the compiler nothing
// to choose: every operation is a statement of its own (`const T tN = a op
// b;`), so that no multiply and add of one expression can be contracted
// into a fused multiply-add; dot, length, normalize, cross, mix and the
// matrix products are written out in the CPU engine's order; signed
// integers wrap through their unsigned bits (C++ leaves a signed overflow
// undefined); integer / and % by zero give 0 and a signed quotient by -1
// the negation (mote_sdiv, mote_srem); a shift's count is taken modulo 32;
// f32 to an integer saturates and a NaN gives 0 (mote_f2s, mote_f2u);
// min, max, clamp and abs are the CPU engine's selects. A storage buffer
// is read and written only below its length (mote_len, the bytes the
// backend binds at buffer 29): a read past it gives 0 and a write past it
// is dropped, the robustness Vulkan's robustBufferAccess gives.
//
// A gpu struct is laid out as std430 says (docs/shader.md §3.2): each
// field at its offset behind explicit padding, a 3-lane vector as a
// packed_float3 (12 bytes, as std430's), and a static_assert of its size.

use std.shader.{Header, Lanes, Type, T, Scalar, Format, Binding, BindKind, Stage, StageKind, Param, Builtin, Un, Bin, Intr, E, S, Block, Range, NONE, Span, msg, fail}

pub const MAX_SRC: usize = 65536
pub type Src = [u8; ..65536]
pub type Name = [u8; ..160]

pub const BUF_LEN: u32 = 29       // the storage buffers' lengths in bytes, [[buffer(29)]]
pub const BUF_PUSH: u32 = 30      // the push binding, [[buffer(30)]]
pub const MAX_PUSH: u32 = 4096    // a push block's bytes: what setBytes:length:atIndex: takes

// One shader being written.
struct Cx {
    o: Src,
    ind: u32,
    tmp: u32,
    kind: StageKind,
    stage: u16,
    dead: bool,
    used: u32,          // the stage's bindings (reads | writes)
    first: [u32; ..8],  // each stage's text: its I/O structs and its function
    len: [u32; ..8],
}

// A shader's source and each stage's part of it (mote size --shader).
pub struct Lowered {
    pub src: Src,
    pub first: [u32; ..8],
    pub len: [u32; ..8],
}

// ---- text ---------------------------------------------------------------------------

#[comptime]
fn w(c: &mut Cx, s: &[u8]) {
    for ch in s {
        c.o.push(ch)
    }
}

#[comptime]
fn dnum(v: u64) -> [u8; ..20] {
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

#[comptime]
fn wn(c: &mut Cx, v: u64) {
    for ch in dnum(v) {
        c.o.push(ch)
    }
}

#[comptime]
fn hex(v: u64) -> [u8; ..20] {
    var r: [u8; ..20] = [b'0', b'x']
    var k: u32 = 8
    while k > 0 {
        k -= 1
        let d = ((v >> (4 * k)) & 15) as u8
        r.push(if d < 10 { b'0' + d } else { b'a' + d - 10 })
    }
    r
}

#[comptime]
fn ln(c: &mut Cx) {
    for _ in 0..c.ind {
        w(c, "    ")
    }
}

#[comptime]
fn nm(s: &[u8]) -> Name {
    var n: Name = []
    for ch in s {
        n.push(ch)
    }
    n
}

#[comptime]
fn cat(a: &[u8], b: &[u8]) -> Name {
    var n: Name = []
    for ch in a {
        n.push(ch)
    }
    for ch in b {
        n.push(ch)
    }
    n
}

#[comptime]
fn cat3(a: &[u8], b: &[u8], d: &[u8]) -> Name {
    var n = cat(a, b)
    for ch in d {
        n.push(ch)
    }
    n
}

#[comptime]
fn numname(v: u64) -> Name {
    var n: Name = []
    for ch in dnum(v) {
        n.push(ch)
    }
    n
}

// A name C++ or Metal reserves, which a field of a gpu struct may be.
#[comptime]
fn reserved(s: &[u8]) -> bool {
    s == "auto" || s == "bool" || s == "case" || s == "char" || s == "class" || s == "const" ||
        s == "default" || s == "delete" || s == "device" || s == "do" || s == "double" ||
        s == "explicit" || s == "float" || s == "fragment" || s == "friend" || s == "goto" ||
        s == "half" || s == "int" || s == "kernel" || s == "long" || s == "new" ||
        s == "operator" || s == "private" || s == "public" || s == "register" || s == "short" ||
        s == "signed" || s == "sizeof" || s == "static" || s == "switch" || s == "template" ||
        s == "this" || s == "thread" || s == "typedef" || s == "uint" || s == "union" ||
        s == "unsigned" || s == "vertex" || s == "void" || s == "volatile" || s == "constant" ||
        s == "sampler" || s == "texture" || s == "threadgroup" || s == "uchar" || s == "ushort" ||
        s == "namespace" || s == "using" || s == "typename" || s == "inline"
}

#[comptime]
fn field_name(s: &[u8]) -> Name {
    if reserved(s) { cat(s, "_") } else { nm(s) }
}

// ---- types --------------------------------------------------------------------------

#[comptime]
fn scalar_name(s: Scalar, sp: Span) -> Name {
    match s {
        Scalar.Bool => nm("bool"),
        Scalar.I32 => nm("int"),
        Scalar.U32 => nm("uint"),
        Scalar.F32 => nm("float"),
        Scalar.Q(_, _) => fail(sp, &msg("q<I,F> lanes are the CPU-lanes engine's: engine 'msl' has no fixed point")),
    }
}

// Lane type k as MSL writes a value of it.
#[comptime]
fn tyname(l: &Lanes, k: u16, sp: Span) -> Name {
    let lt = l.types[k as usize]
    match lt.t {
        T.Void => nm("void"),
        T.Scalar(s) => scalar_name(s, sp),
        T.Vec(s, n) => cat(&scalar_name(s, sp), &dnum(n as u64)),
        T.Mat(n, m) => cat3("float", &dnum(n as u64), &cat("x", &dnum(m as u64))),
        T.Array(e, n) => {
            let en = tyname(l, e, sp)
            var r = cat3("array<", &en, ", ")
            for ch in dnum(n as u64) {
                r.push(ch)
            }
            r.push(b'>')
            r
        }
        T.Struct(s) => nm(&l.structs[s as usize].name),
        T.Texture(_) => nm("texture2d<float>"),
        T.Sampler => nm("sampler"),
        T.Position => fail(sp, &msg("a Position is a vertex stage's result, not a value")),
    }
}

#[comptime]
fn scalar_of(l: &Lanes, k: u16) -> Scalar {
    match l.types[k as usize].t {
        T.Scalar(s) => s,
        T.Vec(s, _) => s,
        T.Mat(_, _) => Scalar.F32,
        _ => Scalar.U32,
    }
}

#[comptime]
fn lanes_of(l: &Lanes, k: u16) -> u32 {
    match l.types[k as usize].t {
        T.Vec(_, n) => n as u32,
        _ => 1,
    }
}

#[comptime]
fn mat_of(l: &Lanes, k: u16) -> (u32, u32) {
    match l.types[k as usize].t {
        T.Mat(n, m) => (n as u32, m as u32),
        _ => (0, 0),
    }
}

// The unsigned type of the same shape (the bits a signed value wraps in).
#[comptime]
fn uname(l: &Lanes, k: u16) -> Name {
    let n = lanes_of(l, k)
    if n == 1 { nm("uint") } else { cat("uint", &dnum(n as u64)) }
}

#[comptime]
fn is_packed(l: &Lanes, k: u16) -> bool {
    match l.types[k as usize].t {
        T.Vec(_, n) => n == 3,
        _ => false,
    }
}

// The bytes MSL gives a field of type k in a struct (a 3-lane vector
// packed), to find the padding before the next.
#[comptime]
fn msl_size(l: &Lanes, k: u16) -> u32 {
    let lt = l.types[k as usize]
    match lt.t {
        T.Vec(_, n) => 4 * n as u32,
        T.Mat(n, m) => (n as u32) * (if m == 3 { 16 } else { 4 * m as u32 }),
        T.Array(e, n) => n * msl_elem(l, e),
        _ => lt.size,
    }
}

// An array element's MSL size (a 3-lane vector unpacked: 16).
#[comptime]
fn msl_elem(l: &Lanes, e: u16) -> u32 {
    match l.types[e as usize].t {
        T.Vec(_, n) => if n == 3 { 16 } else { 4 * n as u32 },
        _ => l.types[e as usize].size,
    }
}

// The gpu structs, in table order (each after the structs of its fields).
#[comptime]
fn structs(c: &mut Cx, l: &Lanes) {
    for s in 0..l.structs.len() {
        let st = l.structs[s]
        w(c, "struct ")
        w(c, &st.name)
        w(c, " {\n")
        var at: u32 = 0
        var pad: u32 = 0
        for f in st.fields.first..st.fields.first + st.fields.len {
            let fd = l.fields[f as usize]
            if fd.offset > at {
                w(c, "    uchar pad")
                wn(c, pad as u64)
                w(c, "[")
                wn(c, (fd.offset - at) as u64)
                w(c, "];\n")
                pad += 1
                at = fd.offset
            }
            w(c, "    ")
            if is_packed(l, fd.ty) {
                w(c, "packed_")
            }
            w(c, &tyname(l, fd.ty, fd.sp))
            w(c, " ")
            w(c, &field_name(&fd.name))
            w(c, ";\n")
            at += msl_size(l, fd.ty)
        }
        if st.size > at {
            w(c, "    uchar pad")
            wn(c, pad as u64)
            w(c, "[")
            wn(c, (st.size - at) as u64)
            w(c, "];\n")
        }
        w(c, "};\nstatic_assert(sizeof(")
        w(c, &st.name)
        w(c, ") == ")
        wn(c, st.size as u64)
        w(c, ", \"std430\");\n")
    }
}

// ---- the prelude ---------------------------------------------------------------------

#[comptime]
fn prelude(c: &mut Cx) {
    w(c, "#include <metal_stdlib>\nusing namespace metal;\n// a multiply and an add stay two roundings (docs/shader.md 7.1); each is its own statement too\n#pragma METAL fp contract(off)\n")
    w(c, "// Lane Mote's integer division (docs/shader.md 7.1): by 0 gives 0, a signed quotient by -1 the negation\n")
    w(c, "template <typename T> inline T mote_udiv(T a, T b) { return select(a / select(b, T(1), b == T(0)), T(0), b == T(0)); }\n")
    w(c, "template <typename T> inline T mote_urem(T a, T b) { return select(a % select(b, T(1), b == T(0)), T(0), b == T(0)); }\n")
    w(c, "template <typename T, typename U> inline T mote_sdiv(T a, T b) {\n")
    w(c, "    auto z = b == T(0); auto m = b == T(-1);\n")
    w(c, "    T q = a / select(b, T(1), z | m);\n")
    w(c, "    return select(select(q, as_type<T>(U(0) - as_type<U>(a)), m), T(0), z);\n}\n")
    w(c, "template <typename T> inline T mote_srem(T a, T b) {\n")
    w(c, "    auto z = b == T(0); auto m = b == T(-1);\n")
    w(c, "    return select(a % select(b, T(1), z | m), T(0), z | m);\n}\n")
    w(c, "// f32 to an integer: toward zero, saturating (2^31 and up the maximum), NaN 0\n")
    w(c, "template <typename I, typename F> inline I mote_f2s(F x) {\n")
    w(c, "    return select(select(I(clamp(x, F(-2147483648.0f), F(2147483520.0f))), I(2147483647), x >= F(2147483648.0f)), I(0), isnan(x));\n}\n")
    w(c, "template <typename I, typename F> inline I mote_f2u(F x) {\n")
    w(c, "    return select(select(I(clamp(x, F(0.0f), F(4294967040.0f))), I(4294967295u), x >= F(4294967296.0f)), I(0), isnan(x));\n}\n")
}

// ---- values -----------------------------------------------------------------------------

#[comptime]
fn fresh(c: &mut Cx) -> Name {
    let t = cat("t", &dnum(c.tmp as u64))
    c.tmp += 1
    t
}

// `const T tN = ` for a value of type k; the caller writes the rest and ends it.
#[comptime]
fn def(c: &mut Cx, l: &Lanes, k: u16, sp: Span) -> Name {
    let t = fresh(c)
    ln(c)
    w(c, "const ")
    w(c, &tyname(l, k, sp))
    w(c, " ")
    w(c, &t)
    w(c, " = ")
    t
}

#[comptime]
fn end(c: &mut Cx) {
    w(c, ";\n")
}

// A literal of type k (scalar, splatted to its vector) of the bits b.
#[comptime]
fn konst(l: &Lanes, k: u16, b: u64, text: &[u8], sp: Span) -> Name {
    let s = scalar_of(l, k)
    let one = match s {
        Scalar.Bool => nm(if b != 0 { "true" } else { "false" }),
        Scalar.U32 => cat(&dnum(b & 0xFFFF_FFFF), "u"),
        Scalar.I32 => {
            if b & 0x8000_0000 != 0 {
                cat3("as_type<int>(", &hex(b & 0xFFFF_FFFF), "u)")
            } else {
                numname(b & 0xFFFF_FFFF)
            }
        }
        Scalar.F32 => cat3("as_type<float>(", &hex(b & 0xFFFF_FFFF), "u)"),
        Scalar.Q(_, _) => fail(sp, &msg("q<I,F> lanes are the CPU-lanes engine's: engine 'msl' has no fixed point")),
    }
    let _ = text
    if lanes_of(l, k) == 1 {
        return one
    }
    cat3(&tyname(l, k, sp), "(", &cat(&one, ")"))
}

// A place: its lvalue, the bound check that guards it (empty: none) and
// whether it is a packed field (read through its unpacked type).
struct P {
    s: Name,
    guard: Name,
    packed: bool,
}

#[comptime]
fn bind_name(l: &Lanes, b: u8) -> Name {
    cat("b_", &l.bindings[b as usize].name)
}

#[comptime]
fn local_name(l: &Lanes, k: u16) -> Name {
    cat3(&l.locals[k as usize].name, "_", &dnum(k as u64))
}

// The place e (a var, a binding's value, a field, an element, a lane), or none.
#[comptime]
fn place(c: &mut Cx, l: &Lanes, e: u16) -> Option<P> {
    let x = l.exprs[e as usize]
    match x.e {
        E.Local(k) => {
            if l.locals[k as usize].mutable {
                Some(P { s: local_name(l, k), guard: [], packed: false })
            } else {
                None
            }
        }
        E.Bind(b) => {
            let bd = l.bindings[b as usize]
            if bd.kind == BindKind.Uniform || bd.kind == BindKind.Push {
                Some(P { s: bind_name(l, b), guard: [], packed: false })
            } else {
                None
            }
        }
        E.Field(base, f) => {
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            var s = bp.s
            s.push(b'.')
            for ch in field_name(&l.fields[f as usize].name) {
                s.push(ch)
            }
            Some(P { s: s, guard: bp.guard, packed: is_packed(l, x.ty) })
        }
        E.Index(base, i) => {
            let bx = l.exprs[base as usize]
            if let E.Bind(b) = bx.e {
                if l.bindings[b as usize].kind == BindKind.Storage {
                    let iv = value(c, l, i)
                    var s = bind_name(l, b)
                    s.push(b'[')
                    for ch in iv {
                        s.push(ch)
                    }
                    s.push(b']')
                    let g = cat3(&iv, " < n_", &l.bindings[b as usize].name)
                    return Some(P { s: s, guard: g, packed: false })
                }
            }
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            let iv = value(c, l, i)
            var s = bp.s
            s.push(b'[')
            for ch in iv {
                s.push(ch)
            }
            s.push(b']')
            Some(P { s: s, guard: bp.guard, packed: false })
        }
        E.Swizzle(base, n, sel) => {
            if n != 1 {
                return None
            }
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            var s = bp.s
            s.push(b'.')
            s.push(lane_char(sel & 3))
            Some(P { s: s, guard: bp.guard, packed: false })
        }
        _ => None,
    }
}

#[comptime]
fn lane_char(j: u8) -> u8 {
    if j == 0 { b'x' } else if j == 1 { b'y' } else if j == 2 { b'z' } else { b'w' }
}

// The value of a place: guarded (a storage element past the buffer's
// length reads 0), unpacked.
#[comptime]
fn load(c: &mut Cx, l: &Lanes, p: &P, k: u16, sp: Span) -> Name {
    let tn = tyname(l, k, sp)
    if p.guard.len() == 0 && !p.packed {
        let t = def(c, l, k, sp)
        w(c, &p.s)
        end(c)
        return t
    }
    let t = def(c, l, k, sp)
    if p.guard.len() > 0 {
        w(c, &p.guard)
        w(c, " ? ")
    }
    if p.packed {
        w(c, &tn)
        w(c, "(")
        w(c, &p.s)
        w(c, ")")
    } else {
        w(c, &p.s)
    }
    if p.guard.len() > 0 {
        w(c, " : ")
        w(c, &tn)
        w(c, "{}")
    }
    end(c)
    t
}

#[comptime]
fn value(c: &mut Cx, l: &Lanes, e: u16) -> Name {
    let x = l.exprs[e as usize]
    match x.e {
        E.Lit(k) => konst(l, x.ty, l.lits[k as usize].bits, &l.lits[k as usize].text, x.sp),
        E.Local(k) => local_name(l, k),
        E.Param(k) => param_value(l, k),
        E.Bind(b) => {
            let bd = l.bindings[b as usize]
            if bd.kind == BindKind.Uniform || bd.kind == BindKind.Push {
                let t = def(c, l, x.ty, x.sp)
                w(c, &bind_name(l, b))
                end(c)
                return t
            }
            bind_name(l, b)
        }
        E.Field(base, f) => {
            if let Some(p) = place(c, l, e) {
                return load(c, l, &p, x.ty, x.sp)
            }
            let bv = value(c, l, base)
            let t = def(c, l, x.ty, x.sp)
            if is_packed(l, x.ty) {
                w(c, &tyname(l, x.ty, x.sp))
                w(c, "(")
            }
            w(c, &bv)
            w(c, ".")
            w(c, &field_name(&l.fields[f as usize].name))
            if is_packed(l, x.ty) {
                w(c, ")")
            }
            end(c)
            t
        }
        E.Index(base, i) => {
            if let Some(p) = place(c, l, e) {
                return load(c, l, &p, x.ty, x.sp)
            }
            let bv = value(c, l, base)
            let iv = value(c, l, i)
            let t = def(c, l, x.ty, x.sp)
            w(c, &bv)
            w(c, "[")
            w(c, &iv)
            w(c, "]")
            end(c)
            t
        }
        E.Swizzle(base, n, sel) => {
            let bv = value(c, l, base)
            let t = def(c, l, x.ty, x.sp)
            w(c, &bv)
            w(c, ".")
            for j in 0..n {
                c.o.push(lane_char((sel >> (2 * j)) & 3))
            }
            end(c)
            t
        }
        E.Len(b) => cat("n_", &l.bindings[b as usize].name),
        E.Unary(op, a) => unary(c, l, op, a, x.ty, x.sp),
        E.Binary(op, a, b) => {
            if op == Bin.LAnd || op == Bin.LOr {
                return logical(c, l, op, a, b, x.ty, x.sp)
            }
            let av = value(c, l, a)
            let bv = value(c, l, b)
            binary(c, l, op, &av, &bv, l.exprs[a as usize].ty, l.exprs[b as usize].ty, x.ty, x.sp)
        }
        E.Convert(a) => convert(c, l, a, x.ty, x.sp),
        E.Splat(a) => {
            let av = value(c, l, a)
            let t = def(c, l, x.ty, x.sp)
            w(c, &tyname(l, x.ty, x.sp))
            w(c, "(")
            w(c, &av)
            w(c, ")")
            end(c)
            t
        }
        E.Construct(r) => construct(c, l, r, x.ty, x.sp),
        E.Call(f, r) => call(c, l, f, r, x.ty, x.sp),
        E.Position(_) => fail(x.sp, &msg("a Position is returned, not used as a value")),
    }
}

// A stage input by its parameter's name in the entry's signature.
#[comptime]
fn param_value(l: &Lanes, k: u16) -> Name {
    let pr = l.params[k as usize]
    match pr.builtin {
        Builtin.Id => nm("mote_gid.x"),
        Builtin.LocalId => nm("mote_lid.x"),
        Builtin.WorkgroupId => nm("mote_wid.x"),
        Builtin.Instance => nm("mote_iid"),
        Builtin.Vertex => nm("mote_vid"),
        Builtin.Pixel => nm("mote_in.pos"),
        Builtin.Varying => cat("mote_in.v", &dnum(pr.location as u64)),
    }
}

#[comptime]
fn construct(c: &mut Cx, l: &Lanes, r: Range, k: u16, sp: Span) -> Name {
    var vs: [Name; ..64] = []
    for i in r.first..r.first + r.len {
        vs.push(value(c, l, l.args[i as usize]))
    }
    match l.types[k as usize].t {
        T.Struct(s) => {
            // field by field: the padding has no value to give
            let t = fresh(c)
            ln(c)
            w(c, &l.structs[s as usize].name)
            w(c, " ")
            w(c, &t)
            w(c, ";\n")
            let st = l.structs[s as usize]
            var j: usize = 0
            for f in st.fields.first..st.fields.first + st.fields.len {
                ln(c)
                w(c, &t)
                w(c, ".")
                w(c, &field_name(&l.fields[f as usize].name))
                w(c, " = ")
                w(c, &vs[j])
                w(c, ";\n")
                j += 1
            }
            t
        }
        T.Array(_, _) => {
            let t = def(c, l, k, sp)
            w(c, "{{")
            for j in 0..vs.len() {
                if j > 0 {
                    w(c, ", ")
                }
                w(c, &vs[j])
            }
            w(c, "}}")
            end(c)
            t
        }
        _ => {
            let t = def(c, l, k, sp)
            w(c, &tyname(l, k, sp))
            w(c, "(")
            for j in 0..vs.len() {
                if j > 0 {
                    w(c, ", ")
                }
                w(c, &vs[j])
            }
            w(c, ")")
            end(c)
            t
        }
    }
}

#[comptime]
fn unary(c: &mut Cx, l: &Lanes, op: Un, a: u16, k: u16, sp: Span) -> Name {
    let av = value(c, l, a)
    let s = scalar_of(l, k)
    let t = def(c, l, k, sp)
    match op {
        Un.Neg => {
            if s == Scalar.F32 {
                w(c, "-")
                w(c, &av)
            } else if s == Scalar.I32 {
                wrap_i(c, l, k, sp, "0", "-", &av)
            } else {
                w(c, &uname(l, k))
                w(c, "(0) - ")
                w(c, &av)
            }
        }
        Un.Not => {
            w(c, "!")
            w(c, &av)
        }
        Un.Inv => {
            w(c, "~")
            w(c, &av)
        }
    }
    end(c)
    t
}

// as_type<T>(as_type<U>(a) op as_type<U>(b)): a signed operation that wraps.
#[comptime]
fn wrap_i(c: &mut Cx, l: &Lanes, k: u16, sp: Span, a: &[u8], op: &[u8], b: &[u8]) {
    let u = uname(l, k)
    w(c, "as_type<")
    w(c, &tyname(l, k, sp))
    w(c, ">(")
    if a == "0" {
        w(c, &u)
        w(c, "(0)")
    } else {
        w(c, "as_type<")
        w(c, &u)
        w(c, ">(")
        w(c, a)
        w(c, ")")
    }
    w(c, " ")
    w(c, op)
    w(c, " as_type<")
    w(c, &u)
    w(c, ">(")
    w(c, b)
    w(c, "))")
}

// a && b, a || b: b only when it decides, as Mote evaluates it.
#[comptime]
fn logical(c: &mut Cx, l: &Lanes, op: Bin, a: u16, b: u16, k: u16, sp: Span) -> Name {
    let av = value(c, l, a)
    let t = fresh(c)
    ln(c)
    w(c, "bool ")
    w(c, &t)
    w(c, " = ")
    w(c, &av)
    w(c, ";\n")
    ln(c)
    w(c, if op == Bin.LAnd { "if (" } else { "if (!" })
    w(c, &t)
    w(c, ") {\n")
    c.ind += 1
    let bv = value(c, l, b)
    ln(c)
    w(c, &t)
    w(c, " = ")
    w(c, &bv)
    w(c, ";\n")
    c.ind -= 1
    ln(c)
    w(c, "}\n")
    let _ = k
    let _ = sp
    t
}

// a op b of operand types ka, kb into type k.
#[comptime]
fn binary(c: &mut Cx, l: &Lanes, op: Bin, a: &[u8], b: &[u8], ka: u16, kb: u16, k: u16, sp: Span) -> Name {
    let s = scalar_of(l, ka)
    let (an, _) = mat_of(l, ka)
    let (bn, _) = mat_of(l, kb)
    if op == Bin.Mul && (an > 0 || bn > 0) {
        return matmul(c, l, a, b, ka, kb, k, sp)
    }
    let t = def(c, l, k, sp)
    let sg = s == Scalar.I32
    let un = s == Scalar.U32
    match op {
        Bin.Add => if sg { wrap_i(c, l, k, sp, a, "+", b) } else { infix(c, a, " + ", b) },
        Bin.Sub => if sg { wrap_i(c, l, k, sp, a, "-", b) } else { infix(c, a, " - ", b) },
        Bin.Mul => if sg { wrap_i(c, l, k, sp, a, "*", b) } else { infix(c, a, " * ", b) },
        Bin.Div => {
            if sg {
                call2(c, &cat3("mote_sdiv<", &tyname(l, k, sp), &cat3(", ", &uname(l, k), ">")), a, b)
            } else if un {
                call2(c, "mote_udiv", a, b)
            } else {
                infix(c, a, " / ", b)
            }
        }
        Bin.Rem => if sg { call2(c, "mote_srem", a, b) } else { call2(c, "mote_urem", a, b) },
        Bin.And => infix(c, a, " & ", b),
        Bin.Or => infix(c, a, " | ", b),
        Bin.Xor => infix(c, a, " ^ ", b),
        Bin.Shl => {
            let u = uname(l, k)
            if sg {
                w(c, "as_type<")
                w(c, &tyname(l, k, sp))
                w(c, ">(as_type<")
                w(c, &u)
                w(c, ">(")
                w(c, a)
                w(c, ") << (")
                w(c, &u)
                w(c, "(")
                w(c, b)
                w(c, ") & 31u))")
            } else {
                w(c, a)
                w(c, " << (")
                w(c, &u)
                w(c, "(")
                w(c, b)
                w(c, ") & 31u)")
            }
        }
        Bin.Shr => {
            let u = uname(l, k)
            w(c, a)
            w(c, " >> ")
            w(c, &tyname(l, k, sp))
            w(c, "(")
            w(c, &u)
            w(c, "(")
            w(c, b)
            w(c, ") & 31u)")
        }
        Bin.Eq => infix(c, a, " == ", b),
        Bin.Ne => infix(c, a, " != ", b),
        Bin.Lt => infix(c, a, " < ", b),
        Bin.Le => infix(c, a, " <= ", b),
        Bin.Gt => infix(c, a, " > ", b),
        Bin.Ge => infix(c, a, " >= ", b),
        Bin.LAnd => infix(c, a, " && ", b),
        Bin.LOr => infix(c, a, " || ", b),
    }
    end(c)
    t
}

#[comptime]
fn infix(c: &mut Cx, a: &[u8], op: &[u8], b: &[u8]) {
    w(c, a)
    w(c, op)
    w(c, b)
}

#[comptime]
fn call2(c: &mut Cx, f: &[u8], a: &[u8], b: &[u8]) {
    w(c, f)
    w(c, "(")
    w(c, a)
    w(c, ", ")
    w(c, b)
    w(c, ")")
}

// A component of a value: a vector's lane, a matrix's column and row.
#[comptime]
fn comp(v: &[u8], n: u32, i: u32) -> Name {
    if n == 0 {
        return nm(v)
    }
    var s = nm(v)
    s.push(b'.')
    s.push(lane_char(i as u8))
    s
}

#[comptime]
fn mcomp(v: &[u8], col: u32, row: u32) -> Name {
    var s = nm(v)
    s.push(b'[')
    for ch in dnum(col as u64) {
        s.push(ch)
    }
    s.push(b']')
    s.push(b'.')
    s.push(lane_char(row as u8))
    s
}

// A sum of products a[i] * b[i], each a statement, in the CPU engine's
// order (left to right): its float name.
#[comptime]
fn sum_products(c: &mut Cx, l: &Lanes, a: &[Name], b: &[Name], sp: Span) -> Name {
    let f = f32_ty(l)
    var acc: Name = []
    for i in 0..a.len() {
        let p = def(c, l, f, sp)
        w(c, &a[i])
        w(c, " * ")
        w(c, &b[i])
        end(c)
        if i == 0 {
            acc = p
        } else {
            let s = def(c, l, f, sp)
            w(c, &acc)
            w(c, " + ")
            w(c, &p)
            end(c)
            acc = s
        }
    }
    acc
}

// The lane type f32 (every shader that has a float has it in its table).
#[comptime]
fn f32_ty(l: &Lanes) -> u16 {
    for i in 0..l.types.len() {
        if let T.Scalar(s) = l.types[i].t {
            if s == Scalar.F32 {
                return i as u16
            }
        }
    }
    0
}

// mat x vec, mat x mat, mat x f32 (column-major), written out as the CPU
// engine sums them: result column j, row r = sum over k of a[k][r] * b[j][k].
#[comptime]
fn matmul(c: &mut Cx, l: &Lanes, a: &[u8], b: &[u8], ka: u16, kb: u16, k: u16, sp: Span) -> Name {
    let (n, m) = mat_of(l, ka)
    let (bn, _) = mat_of(l, kb)
    var parts: [Name; ..16] = []
    if n > 0 && lanes_of(l, kb) == 1 && bn == 0 {
        // mat x f32
        for col in 0..n {
            for r in 0..m {
                let p = def(c, l, f32_ty(l), sp)
                w(c, &mcomp(a, col, r))
                w(c, " * ")
                w(c, b)
                end(c)
                parts.push(p)
            }
        }
    } else {
        let bcols = if bn > 0 { bn } else { 1 }
        for j in 0..bcols {
            for r in 0..m {
                var xs: [Name; ..4] = []
                var ys: [Name; ..4] = []
                for kk in 0..n {
                    xs.push(mcomp(a, kk, r))
                    ys.push(if bn > 0 { mcomp(b, j, kk) } else { comp(b, 1, kk) })
                }
                parts.push(sum_products(c, l, &xs, &ys, sp))
            }
        }
    }
    let t = def(c, l, k, sp)
    w(c, &tyname(l, k, sp))
    w(c, "(")
    let (rn, rm) = mat_of(l, k)
    if rn > 0 {
        // a matrix: its columns
        for col in 0..rn {
            if col > 0 {
                w(c, ", ")
            }
            w(c, "float")
            wn(c, rm as u64)
            w(c, "(")
            for r in 0..rm {
                if r > 0 {
                    w(c, ", ")
                }
                w(c, &parts[(col * rm + r) as usize])
            }
            w(c, ")")
        }
    } else {
        for i in 0..parts.len() {
            if i > 0 {
                w(c, ", ")
            }
            w(c, &parts[i])
        }
    }
    w(c, ")")
    end(c)
    t
}

// `as` (docs/shader.md §7.4).
#[comptime]
fn convert(c: &mut Cx, l: &Lanes, a: u16, k: u16, sp: Span) -> Name {
    let ka = l.exprs[a as usize].ty
    let fs = scalar_of(l, ka)
    let to = scalar_of(l, k)
    let v = value(c, l, a)
    if fs == to {
        return v
    }
    let tn = tyname(l, k, sp)
    let t = def(c, l, k, sp)
    if fs == Scalar.Bool {
        w(c, "select(")
        w(c, &tn)
        w(c, "(0), ")
        w(c, &tn)
        w(c, "(1), ")
        w(c, &v)
        w(c, ")")
    } else if to == Scalar.F32 {
        w(c, &tn)
        w(c, "(")
        w(c, &v)
        w(c, ")")
    } else if fs == Scalar.F32 {
        w(c, if to == Scalar.I32 { "mote_f2s<" } else { "mote_f2u<" })
        w(c, &tn)
        w(c, ">(")
        w(c, &v)
        w(c, ")")
    } else {
        w(c, "as_type<")
        w(c, &tn)
        w(c, ">(")
        w(c, &v)
        w(c, ")")
    }
    end(c)
    t
}

// ---- intrinsics ----------------------------------------------------------------------

#[comptime]
fn arg(l: &Lanes, r: Range, i: u16) -> u16 { l.args[(r.first + i) as usize] }

#[comptime]
fn call(c: &mut Cx, l: &Lanes, f: Intr, r: Range, k: u16, sp: Span) -> Name {
    match f {
        Intr.Dot | Intr.Length | Intr.Normalize => {
            let a0 = arg(l, r, 0)
            let a = value(c, l, a0)
            let b = if f == Intr.Dot { value(c, l, arg(l, r, 1)) } else { a }
            let n = lanes_of(l, l.exprs[a0 as usize].ty)
            var xs: [Name; ..4] = []
            var ys: [Name; ..4] = []
            for i in 0..n {
                xs.push(comp(&a, n, i))
                ys.push(comp(&b, n, i))
            }
            let d = sum_products(c, l, &xs, &ys, sp)
            if f == Intr.Dot {
                return d
            }
            let fl = f32_ty(l)
            let len = def(c, l, fl, sp)
            w(c, "precise::sqrt(")
            w(c, &d)
            w(c, ")")
            end(c)
            if f == Intr.Length {
                return len
            }
            let t = def(c, l, k, sp)
            w(c, &a)
            w(c, " / ")
            w(c, &len)
            end(c)
            t
        }
        Intr.Cross => {
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            var parts: [Name; ..3] = []
            let fl = f32_ty(l)
            for i in 0..3 {
                let x = (i + 1) % 3
                let y = (i + 2) % 3
                let p = def(c, l, fl, sp)
                w(c, &comp(&a, 3, x))
                w(c, " * ")
                w(c, &comp(&b, 3, y))
                end(c)
                let q = def(c, l, fl, sp)
                w(c, &comp(&a, 3, y))
                w(c, " * ")
                w(c, &comp(&b, 3, x))
                end(c)
                let s = def(c, l, fl, sp)
                w(c, &p)
                w(c, " - ")
                w(c, &q)
                end(c)
                parts.push(s)
            }
            let t = def(c, l, k, sp)
            w(c, "float3(")
            w(c, &parts[0])
            w(c, ", ")
            w(c, &parts[1])
            w(c, ", ")
            w(c, &parts[2])
            w(c, ")")
            end(c)
            t
        }
        Intr.Mix => {
            // a + (b - a) * t, each a statement (t splatted when a scalar)
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            let tv = value(c, l, arg(l, r, 2))
            let d = def(c, l, k, sp)
            w(c, &b)
            w(c, " - ")
            w(c, &a)
            end(c)
            let p = def(c, l, k, sp)
            w(c, &d)
            w(c, " * ")
            w(c, &tv)
            end(c)
            let t = def(c, l, k, sp)
            w(c, &a)
            w(c, " + ")
            w(c, &p)
            end(c)
            t
        }
        Intr.Sin | Intr.Cos | Intr.Sqrt | Intr.Floor => {
            let a = value(c, l, arg(l, r, 0))
            let t = def(c, l, k, sp)
            w(c, match f {
                Intr.Sin => "precise::sin(",
                Intr.Cos => "precise::cos(",
                Intr.Sqrt => "precise::sqrt(",
                _ => "floor(",
            })
            w(c, &a)
            w(c, ")")
            end(c)
            t
        }
        Intr.Abs => {
            // the CPU engine's: x < 0 ? -x : x (an i32's minimum stays itself)
            let a = value(c, l, arg(l, r, 0))
            let s = scalar_of(l, k)
            let tn = tyname(l, k, sp)
            let t = def(c, l, k, sp)
            w(c, "select(")
            w(c, &a)
            w(c, ", ")
            if s == Scalar.F32 {
                w(c, "-")
                w(c, &a)
            } else {
                wrap_i(c, l, k, sp, "0", "-", &a)
            }
            w(c, ", ")
            w(c, &a)
            w(c, " < ")
            w(c, &tn)
            w(c, "(0))")
            end(c)
            t
        }
        Intr.Min | Intr.Max => {
            // min: a < b ? a : b; max: a > b ? a : b
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            let t = def(c, l, k, sp)
            sel(c, &a, &b, if f == Intr.Max { " > " } else { " < " })
            end(c)
            t
        }
        Intr.Clamp => {
            // min(max(x, lo), hi), as the CPU engine
            let x = value(c, l, arg(l, r, 0))
            let lo = value(c, l, arg(l, r, 1))
            let hi = value(c, l, arg(l, r, 2))
            let m = def(c, l, k, sp)
            sel(c, &x, &lo, " > ")
            end(c)
            let t = def(c, l, k, sp)
            sel(c, &m, &hi, " < ")
            end(c)
            t
        }
        Intr.Sample => {
            let tx = value(c, l, arg(l, r, 0))
            let sm = value(c, l, arg(l, r, 1))
            let uv = value(c, l, arg(l, r, 2))
            let t = def(c, l, k, sp)
            w(c, &tx)
            w(c, ".sample(")
            w(c, &sm)
            w(c, ", ")
            w(c, &uv)
            if c.kind != StageKind.Fragment {
                w(c, ", level(0.0f)")   // no derivatives outside a fragment stage
            }
            w(c, ")")
            end(c)
            t
        }
        Intr.Read => {
            let tx = value(c, l, arg(l, r, 0))
            let co = value(c, l, arg(l, r, 1))
            let t = def(c, l, k, sp)
            w(c, &tx)
            w(c, ".read(uint2(")
            w(c, &co)
            w(c, "))")
            if lanes_of(l, k) == 1 {
                w(c, ".x")
            }
            end(c)
            t
        }
        Intr.Write => {
            let tx = value(c, l, arg(l, r, 0))
            let co = value(c, l, arg(l, r, 1))
            let vk = l.exprs[arg(l, r, 2) as usize].ty
            let v = value(c, l, arg(l, r, 2))
            ln(c)
            w(c, &tx)
            w(c, ".write(")
            w(c, if scalar_of(l, vk) == Scalar.U32 { "uint4(" } else { "float4(" })
            w(c, &v)
            w(c, "), uint2(")
            w(c, &co)
            w(c, "));\n")
            nm("")
        }
        Intr.AtomicAdd => {
            let p = match place(c, l, arg(l, r, 0)) {
                Some(pp) => pp,
                None => fail(sp, &msg("engine 'msl': atomic_add's first argument is not a place")),
            }
            let v = value(c, l, arg(l, r, 1))
            let s = scalar_of(l, k)
            let tn = tyname(l, k, sp)
            let t = def(c, l, k, sp)
            if p.guard.len() > 0 {
                w(c, &p.guard)
                w(c, " ? ")
            }
            w(c, "atomic_fetch_add_explicit((device ")
            w(c, if s == Scalar.I32 { "atomic_int" } else { "atomic_uint" })
            w(c, "*)&")
            w(c, &p.s)
            w(c, ", ")
            w(c, &v)
            w(c, ", memory_order_relaxed)")
            if p.guard.len() > 0 {
                w(c, " : ")
                w(c, &tn)
                w(c, "(0)")
            }
            end(c)
            t
        }
        Intr.Barrier => {
            ln(c)
            w(c, "threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup);\n")
            nm("")
        }
        Intr.SubgroupSum => {
            let x = value(c, l, arg(l, r, 0))
            let t = def(c, l, k, sp)
            w(c, "simd_sum(")
            w(c, &x)
            w(c, ")")
            end(c)
            t
        }
    }
}

// select(b, a, a OP b): a where a OP b holds, else b (lane by lane).
#[comptime]
fn sel(c: &mut Cx, a: &[u8], b: &[u8], op: &[u8]) {
    w(c, "select(")
    w(c, b)
    w(c, ", ")
    w(c, a)
    w(c, ", ")
    w(c, a)
    w(c, op)
    w(c, b)
    w(c, ")")
}

// ---- statements -------------------------------------------------------------------------

#[comptime]
fn block(c: &mut Cx, l: &Lanes, b: Block) {
    for k in b.first..b.first + b.len {
        if c.dead {
            return
        }
        stmt(c, l, l.kids[k as usize])
    }
}

#[comptime]
fn store(c: &mut Cx, p: &P, v: &[u8]) {
    ln(c)
    if p.guard.len() > 0 {
        w(c, "if (")
        w(c, &p.guard)
        w(c, ") ")
    }
    w(c, &p.s)
    w(c, " = ")
    w(c, v)
    w(c, ";\n")
}

// `v.yw = e` (and `v.yw op= e`): a swizzle of several lanes of a place,
// written a lane at a time (each lane a place, docs/shader.md §7.4), the
// value computed once. False when p is no such swizzle.
#[comptime]
fn lanes_store(c: &mut Cx, l: &Lanes, p: u16, e: u16, op: Bin, compound: bool, sp: Span) -> bool {
    let x = l.exprs[p as usize]
    let (base, n, sel) = match x.e {
        E.Swizzle(b, n, s) => (b, n, s),
        _ => return false,
    }
    if n < 2 {
        return false
    }
    let bp = match place(c, l, base) {
        Some(b) => b,
        None => fail(sp, &msg("engine 'msl': this expression is not a place")),
    }
    var v = value(c, l, e)
    if compound {
        let old = value(c, l, p)
        v = binary(c, l, op, &old, &v, x.ty, l.exprs[e as usize].ty, x.ty, sp)
    }
    for j in 0..n {
        var s = bp.s
        s.push(b'.')
        s.push(lane_char((sel >> (2 * j)) & 3))
        let lp = P { s: s, guard: bp.guard, packed: false }
        var lv = v
        lv.push(b'.')
        lv.push(lane_char(j))
        store(c, &lp, &lv)
    }
    true
}

#[comptime]
fn stmt(c: &mut Cx, l: &Lanes, s: u16) {
    let st = l.stmts[s as usize]
    match st.s {
        S.Let(k, e) => {
            let lo = l.locals[k as usize]
            let v = value(c, l, e)
            ln(c)
            if !lo.mutable {
                w(c, "const ")
            }
            w(c, &tyname(l, lo.ty, lo.sp))
            w(c, " ")
            w(c, &local_name(l, k))
            w(c, " = ")
            w(c, &v)
            w(c, ";\n")
        }
        S.Assign(p, e) => {
            if lanes_store(c, l, p, e, Bin.Add, false, st.sp) {
                return
            }
            let pp = match place(c, l, p) {
                Some(pp) => pp,
                None => fail(st.sp, &msg("engine 'msl': this expression is not a place")),
            }
            let v = value(c, l, e)
            store(c, &pp, &v)
        }
        S.AssignOp(op, p, e) => {
            if lanes_store(c, l, p, e, op, true, st.sp) {
                return
            }
            let pp = match place(c, l, p) {
                Some(pp) => pp,
                None => fail(st.sp, &msg("engine 'msl': this expression is not a place")),
            }
            let pk = l.exprs[p as usize].ty
            let old = load(c, l, &pp, pk, st.sp)
            let v = value(c, l, e)
            let r = binary(c, l, op, &old, &v, pk, l.exprs[e as usize].ty, pk, st.sp)
            store(c, &pp, &r)
        }
        S.Eval(e) => {
            let _ = value(c, l, e)
        }
        S.If(cond, th, el) => {
            let cv = value(c, l, cond)
            ln(c)
            w(c, "if (")
            w(c, &cv)
            w(c, ") {\n")
            c.ind += 1
            block(c, l, th)
            let dead_t = c.dead
            c.dead = false
            c.ind -= 1
            var dead_e = false
            if el.len > 0 {
                ln(c)
                w(c, "} else {\n")
                c.ind += 1
                block(c, l, el)
                dead_e = c.dead
                c.dead = false
                c.ind -= 1
            }
            ln(c)
            w(c, "}\n")
            c.dead = dead_t && dead_e
        }
        S.For(k, lo_e, hi_e, body) => {
            let lo = l.locals[k as usize]
            let fv = value(c, l, lo_e)
            let tv = value(c, l, hi_e)    // the bounds, once, before the first pass
            let i = local_name(l, k)
            ln(c)
            w(c, "for (")
            w(c, &tyname(l, lo.ty, lo.sp))
            w(c, " ")
            w(c, &i)
            w(c, " = ")
            w(c, &fv)
            w(c, "; ")
            w(c, &i)
            w(c, " < ")
            w(c, &tv)
            w(c, "; ")
            w(c, &i)
            w(c, " += 1) {\n")
            c.ind += 1
            block(c, l, body)
            c.dead = false
            c.ind -= 1
            ln(c)
            w(c, "}\n")
        }
        S.Match(e, arms) => {
            // a chain of ifs (a C++ switch would take a lane's break for its own)
            let ek = l.exprs[e as usize].ty
            let sv = value(c, l, e)
            let signed = scalar_of(l, ek) == Scalar.I32
            let boolean = scalar_of(l, ek) == Scalar.Bool
            var first = true
            var all_dead = true
            var has_default = false
            for a in arms.first..arms.first + arms.len {
                let arm = l.arms[a as usize]
                ln(c)
                if !first {
                    w(c, "} else ")
                }
                if arm.default {
                    has_default = true
                    w(c, if first { "{\n" } else { "{\n" })
                } else {
                    w(c, "if (")
                    var fp = true
                    for p in arm.pats.first..arm.pats.first + arm.pats.len {
                        if !fp {
                            w(c, " || ")
                        }
                        fp = false
                        let v = l.pats[p as usize] & 0xFFFF_FFFF
                        w(c, &sv)
                        w(c, " == ")
                        if boolean {
                            w(c, if v != 0 { "true" } else { "false" })
                        } else if signed && v & 0x8000_0000 != 0 {
                            w(c, "-")
                            wn(c, 0x1_0000_0000 - v)
                        } else {
                            wn(c, v)
                            if !signed {
                                w(c, "u")
                            }
                        }
                    }
                    w(c, ") {\n")
                }
                first = false
                c.ind += 1
                block(c, l, arm.body)
                if !c.dead {
                    all_dead = false
                }
                c.dead = false
                c.ind -= 1
            }
            if !first {
                ln(c)
                w(c, "}\n")
            }
            c.dead = all_dead && has_default
        }
        S.Return(e) => {
            if e != NONE {
                result(c, l, e)
            } else {
                ln(c)
                w(c, "return;\n")
            }
            c.dead = true
        }
        S.Break => {
            ln(c)
            w(c, "break;\n")
            c.dead = true
        }
        S.Continue => {
            ln(c)
            w(c, "continue;\n")
            c.dead = true
        }
    }
}

// A stage's result: a vertex stage's output struct (the clip position,
// then each varying it writes, in index order), a fragment stage's colour.
#[comptime]
fn result(c: &mut Cx, l: &Lanes, e: u16) {
    let x = l.exprs[e as usize]
    if let E.Position(r) = x.e {
        var vs: [Name; ..17] = []
        for i in r.first..r.first + r.len {
            vs.push(value(c, l, l.args[i as usize]))
        }
        let st = l.stages[c.stage as usize]
        ln(c)
        w(c, "mote_")
        w(c, &st.name)
        w(c, "_out mote_out;\n")
        ln(c)
        w(c, "mote_out.pos = ")
        w(c, &vs[0])
        w(c, ";\n")
        ln(c)
        w(c, "mote_out.psize = 1.0f;\n")
        var i: usize = 1
        for k in 0..l.varyings.len() {
            if st.outs & (1 << (k as u32)) != 0 && i < vs.len() {
                ln(c)
                w(c, "mote_out.v")
                wn(c, k as u64)
                w(c, " = ")
                w(c, &vs[i])
                w(c, ";\n")
                i += 1
            }
        }
        ln(c)
        w(c, "return mote_out;\n")
        return
    }
    let v = value(c, l, e)
    ln(c)
    w(c, "return ")
    w(c, &v)
    w(c, ";\n")
}

// ---- a stage ------------------------------------------------------------------------------

#[comptime]
fn texture_type(l: &Lanes, bd: &Binding, st: &Stage, b: u32) -> Name {
    let f = match l.types[bd.ty as usize].t {
        T.Texture(f) => f,
        _ => Format.F32x4,
    }
    let comp = if f == Format.U32 { "uint" } else { "float" }
    let bit: u32 = 1 << b
    let access = if bd.sampled {
        "sample"
    } else if st.reads & bit != 0 && st.writes & bit != 0 {
        "read_write"
    } else if st.writes & bit != 0 {
        "write"
    } else {
        "read"
    }
    cat3("texture2d<", comp, &cat3(", access::", access, ">"))
}

// The entry's parameters: the bindings the stage uses, the storage
// buffers' lengths, the built-ins.
#[comptime]
fn signature(c: &mut Cx, l: &Lanes, st: &Stage) {
    var first = true
    var storage = false
    for b in 0..l.bindings.len() {
        let bd = l.bindings[b]
        let bit: u32 = 1 << (b as u32)
        if (st.reads | st.writes) & bit == 0 {
            continue
        }
        w(c, if first { "\n    " } else { ",\n    " })
        first = false
        let bn = bind_name(l, b as u8)
        match bd.kind {
            BindKind.Uniform => {
                w(c, "constant ")
                w(c, &tyname(l, bd.ty, bd.sp))
                w(c, "& ")
                w(c, &bn)
                w(c, " [[buffer(")
                wn(c, bd.slot as u64)
                w(c, ")]]")
            }
            BindKind.Push => {
                w(c, "constant ")
                w(c, &tyname(l, bd.ty, bd.sp))
                w(c, "& ")
                w(c, &bn)
                w(c, " [[buffer(")
                wn(c, BUF_PUSH as u64)
                w(c, ")]]")
            }
            BindKind.Storage => {
                storage = true
                if st.writes & bit == 0 {
                    w(c, "const ")
                }
                w(c, "device ")
                if let T.Array(e, _) = l.types[bd.ty as usize].t {
                    w(c, &tyname(l, e, bd.sp))
                }
                w(c, "* ")
                w(c, &bn)
                w(c, " [[buffer(")
                wn(c, bd.slot as u64)
                w(c, ")]]")
            }
            BindKind.Texture => {
                w(c, &texture_type(l, &bd, st, b as u32))
                w(c, " ")
                w(c, &bn)
                w(c, " [[texture(")
                wn(c, bd.slot as u64)
                w(c, ")]]")
            }
            BindKind.Sampler => {
                w(c, "sampler ")
                w(c, &bn)
                w(c, " [[sampler(")
                wn(c, bd.slot as u64)
                w(c, ")]]")
            }
        }
    }
    if storage {
        w(c, if first { "\n    " } else { ",\n    " })
        first = false
        w(c, "constant uint* mote_len [[buffer(")
        wn(c, BUF_LEN as u64)
        w(c, ")]]")
    }
    var stage_in = false
    for p in st.params.first..st.params.first + st.params.len {
        let pr = l.params[p as usize]
        let what = match pr.builtin {
            Builtin.Id => "uint3 mote_gid [[thread_position_in_grid]]",
            Builtin.LocalId => "uint3 mote_lid [[thread_position_in_threadgroup]]",
            Builtin.WorkgroupId => "uint3 mote_wid [[threadgroup_position_in_grid]]",
            Builtin.Instance => "uint mote_iid [[instance_id]]",
            Builtin.Vertex => "uint mote_vid [[vertex_id]]",
            _ => "",
        }
        if what.len() > 0 {
            w(c, if first { "\n    " } else { ",\n    " })
            first = false
            w(c, what)
        } else {
            stage_in = true
        }
    }
    if stage_in {
        w(c, if first { "\n    " } else { ",\n    " })
        w(c, "mote_")
        w(c, &st.name)
        w(c, "_in mote_in [[stage_in]]")
    }
}

// A vertex stage's output struct; a fragment stage's input struct.
#[comptime]
fn io_structs(c: &mut Cx, l: &Lanes, st: &Stage) {
    if st.kind == StageKind.Vertex {
        w(c, "struct mote_")
        w(c, &st.name)
        w(c, "_out {\n    float4 pos [[position]];\n    float psize [[point_size]];   // a point list's points are a pixel (docs/gpu.md 10.2)\n")
        for k in 0..l.varyings.len() {
            if st.outs & (1 << (k as u32)) != 0 {
                let vy = l.varyings[k]
                w(c, "    ")
                w(c, &tyname(l, vy.ty, vy.sp))
                w(c, " v")
                wn(c, k as u64)
                w(c, " [[user(locn")
                wn(c, k as u64)
                w(c, ")]];   // ")
                w(c, &vy.name)
                w(c, "\n")
            }
        }
        w(c, "};\n")
    }
    if st.kind == StageKind.Fragment {
        var any = false
        for p in st.params.first..st.params.first + st.params.len {
            let pr = l.params[p as usize]
            if pr.builtin == Builtin.Varying || pr.builtin == Builtin.Pixel {
                any = true
            }
        }
        if !any {
            return
        }
        w(c, "struct mote_")
        w(c, &st.name)
        w(c, "_in {\n")
        for p in st.params.first..st.params.first + st.params.len {
            let pr = l.params[p as usize]
            if pr.builtin == Builtin.Pixel {
                w(c, "    float4 pos [[position]];\n")
            } else if pr.builtin == Builtin.Varying {
                w(c, "    ")
                w(c, &tyname(l, pr.ty, pr.sp))
                w(c, " v")
                wn(c, pr.location as u64)
                w(c, " [[user(locn")
                wn(c, pr.location as u64)
                w(c, ")")
                if scalar_of(l, pr.ty) != Scalar.F32 {
                    w(c, ", flat")
                }
                w(c, "]];   // ")
                w(c, &pr.name)
                w(c, "\n")
            }
        }
        w(c, "};\n")
    }
}

#[comptime]
fn stage(c: &mut Cx, l: &Lanes, k: u16) {
    let st = l.stages[k as usize]
    c.stage = k
    c.kind = st.kind
    c.dead = false
    c.used = st.reads | st.writes
    w(c, "\n")
    let at = c.o.len() as u32
    io_structs(c, l, &st)
    match st.kind {
        StageKind.Compute => w(c, "kernel void "),
        StageKind.Vertex => {
            w(c, "vertex mote_")
            w(c, &st.name)
            w(c, "_out ")
        }
        StageKind.Fragment => w(c, "fragment float4 "),
    }
    w(c, "mote_")
    w(c, &st.name)
    w(c, "(")
    signature(c, l, &st)
    w(c, ") {\n")
    c.ind = 1
    // each storage buffer's elements, from its bytes
    for b in 0..l.bindings.len() {
        let bd = l.bindings[b]
        if bd.kind != BindKind.Storage || c.used & (1 << (b as u32)) == 0 {
            continue
        }
        var stride: u32 = 4
        if let T.Array(e, _) = l.types[bd.ty as usize].t {
            stride = l.types[bd.ty as usize].stride
            if stride == 0 {
                stride = l.types[e as usize].size
            }
        }
        ln(c)
        w(c, "const uint n_")
        w(c, &bd.name)
        w(c, " = mote_len[")
        wn(c, bd.slot as u64)
        w(c, "] / ")
        wn(c, stride as u64)
        w(c, "u;\n")
    }
    block(c, l, st.body)
    if !c.dead && st.kind == StageKind.Vertex {
        w(c, "    return {};\n")   // no path ends here: the parser saw a Position on each
    } else if !c.dead && st.kind == StageKind.Fragment {
        w(c, "    return float4(0.0f);\n")
    }
    c.ind = 0
    w(c, "}\n")
    c.first.push(at)
    c.len.push(c.o.len() as u32 - at)
}

// Whether lane type k holds a q<I,F> (a field of a struct, an element).
#[comptime]
fn has_q(l: &Lanes, k: u16, depth: u32) -> bool {
    if depth > 8 {
        return false
    }
    match l.types[k as usize].t {
        T.Scalar(s) => if let Scalar.Q(_, _) = s { true } else { false },
        T.Vec(s, _) => if let Scalar.Q(_, _) = s { true } else { false },
        T.Array(e, _) => has_q(l, e, depth + 1),
        T.Struct(st) => {
            let sd = l.structs[st as usize]
            for f in sd.fields.first..sd.fields.first + sd.fields.len {
                if has_q(l, l.fields[f as usize].ty, depth + 1) {
                    return true
                }
            }
            false
        }
        _ => false,
    }
}

// The shader's MSL source: the prelude, its gpu structs, a function per stage.
#[comptime]
pub fn lower_shader(h: &Header, l: &Lanes) -> Lowered {
    // a binding of fixed point is refused at the binding, as the spirv engine refuses it
    for b in l.bindings {
        if has_q(l, b.ty, 0) {
            fail(b.sp, &msg("q<I,F> lanes are the CPU-lanes engine's: engine 'msl' has no fixed point"))
        }
        if b.kind == BindKind.Push && l.types[b.ty as usize].size > MAX_PUSH {
            fail(b.sp, &msg("engine 'msl' takes a push block of at most 4096 bytes (Metal's setBytes); bind a larger struct as a uniform"))
        }
    }
    var c = Cx { o: [], ind: 0, tmp: 0, kind: StageKind.Compute, stage: 0, dead: false, used: 0, first: [], len: [] }
    w(&mut c, "// shader ")
    w(&mut c, &h.name)
    w(&mut c, ": hal.engines.msl (docs/gpu.md 10.2)\n")
    prelude(&mut c)
    structs(&mut c, l)
    for k in 0..l.stages.len() {
        stage(&mut c, l, k as u16)
    }
    // a capped array drops a push past its cap: a source that reached it
    // is one that may have lost its end
    if c.o.len() == MAX_SRC {
        fail(h.sp, &msg("engine 'msl': the shader's MSL source is over MAX_SRC = 65536 bytes (docs/gpu.md §10.2)"))
    }
    Lowered { src: c.o, first: c.first, len: c.len }
}
