// The lane AST to SPIR-V (docs/gpu.md §4): one module per stage, built
// with the writer of spirv.mt from std.shader's typed lane AST
// (docs/shader.md §9). Everything is #[comptime].
//
// A stage's module declares only the bindings the stage uses, each in a
// Block struct of its own (a uniform or push value as its one member, a
// storage buffer's elements as a runtime array), NonWritable where the
// stage does not write it; its inputs are the built-ins and varyings it
// takes; a `var` is a Function variable, a `let` a value; control flow is
// structured (§4.2); float arithmetic is NoContraction (a lane computes
// what the CPU-lanes engine computes, bit for bit).

use std.shader.{Header, Lanes, Type, T, Scalar, Format, Binding, BindKind, Stage, StageKind, Param, Builtin, Un, Bin, Intr, E, S, Block, Range, NONE, Span, msg, fail}

pub const DECO_NO_CONTRACTION: u32 = 42
pub const OP_IS_NAN: u32 = 156
pub const OP_F_UNORD_NOT_EQUAL: u32 = 183
pub const GLSL_NCLAMP: u32 = 81
pub const FORMAT_RGBA32F: u32 = 1
pub const FORMAT_RGBA8: u32 = 4
pub const FORMAT_R32F: u32 = 3
pub const FORMAT_R32UI: u32 = 33
pub const MAX_LOOPS: usize = 16

// One stage being lowered.
struct Cx {
    m: Module,
    stage: u16,
    kind: StageKind,
    tys: [u32; ..64],        // the SPIR-V type of each lane type (0: not yet)
    ptys: [u32; ..64],       // its pointer type, by storage class: made on demand
    bvar: [u32; ..16],       // each binding's variable (0: the stage does not use it)
    bsc: [u32; ..16],        // its storage class
    pval: [u32; ..64],       // each stage input's value, loaded at the entry
    lvar: [u32; ..64],       // a var's Function variable
    lval: [u32; ..64],       // a let's value
    iface: [u32; ..32],      // the entry point's Input and Output variables
    pos_out: u32,            // vertex: the Position output; fragment: the colour output
    psize_out: u32,          // vertex: the PointSize output (a point list's points are a pixel)
    vary_out: [u32; ..16],   // vertex: each varying's output variable
    merge: [u32; ..16],      // the loops open: their merge blocks
    cont: [u32; ..16],       // and continue targets
    cur: u32,                // the block being written
    dead: bool,              // the block ended (a return, break or continue)
}

// ---- types ---------------------------------------------------------------------------

#[comptime]
fn scalar_ty(m: &mut Module, s: Scalar, sp: Span) -> u32 {
    match s {
        Scalar.Bool => t_bool(m),
        Scalar.I32 => t_i32(m),
        Scalar.U32 => t_u32(m),
        Scalar.F32 => t_f32(m),
        Scalar.Q(_, _) => fail(sp, &msg("q<I,F> lanes are the CPU-lanes engine's: engine 'spirv' has no fixed point")),
    }
}

// The SPIR-V type of lane type k, made the first time (a struct with its
// member offsets, a matrix member ColMajor with its stride, an array with
// its stride).
#[comptime]
fn ty(c: &mut Cx, l: &Lanes, k: u16, sp: Span) -> u32 {
    let i = k as usize
    while c.tys.len() <= i {
        c.tys.push(0)
    }
    if c.tys[i] != 0 {
        return c.tys[i]
    }
    let lt = l.types[i]
    let r = match lt.t {
        T.Void => t_void(&mut c.m),
        T.Scalar(s) => scalar_ty(&mut c.m, s, sp),
        T.Vec(s, n) => {
            let e = scalar_ty(&mut c.m, s, sp)
            t_vec(&mut c.m, e, n as u32)
        }
        T.Mat(n, mm) => {
            let f = t_f32(&mut c.m)
            let col = t_vec(&mut c.m, f, mm as u32)
            t_mat(&mut c.m, col, n as u32)
        }
        T.Array(e, n) => {
            let et = ty(c, l, e, sp)
            let a = if n == 0 { t_rtarray(&mut c.m, et) } else { t_array(&mut c.m, et, n) }
            if lt.stride != 0 && !decorated(&c.m, a) {
                decorate(&mut c.m, a, DECO_ARRAY_STRIDE, &[lt.stride])
            }
            a
        }
        T.Struct(s) => {
            let st = l.structs[s as usize]
            var members: [u32; ..32] = []
            for f in st.fields.first..st.fields.first + st.fields.len {
                members.push(ty(c, l, l.fields[f as usize].ty, sp))
            }
            let r = t_struct(&mut c.m, &members)
            name(&mut c.m, r, &st.name)
            var k2: u32 = 0
            for f in st.fields.first..st.fields.first + st.fields.len {
                let fd = l.fields[f as usize]
                member_name(&mut c.m, r, k2, &fd.name)
                member_decorate(&mut c.m, r, k2, DECO_OFFSET, &[fd.offset])
                if let T.Mat(_, _) = l.types[fd.ty as usize].t {
                    member_decorate(&mut c.m, r, k2, DECO_COL_MAJOR, &[])
                    member_decorate(&mut c.m, r, k2, DECO_MATRIX_STRIDE, &[l.types[fd.ty as usize].stride])
                }
                k2 += 1
            }
            r
        }
        T.Texture(f) => {
            let fl = t_f32(&mut c.m)
            let u = t_u32(&mut c.m)
            t_image(&mut c.m, if f == Format.U32 { u } else { fl }, 1, FORMAT_UNKNOWN)
        }
        T.Sampler => t_sampler(&mut c.m),
        T.Position => fail(sp, &msg("a Position is a vertex stage's result, not a value")),
    }
    c.tys[i] = r
    r
}

// Whether an ArrayStride decoration was put on id already (an array type
// is made once, and decorated once).
#[comptime]
fn decorated(m: &Module, target: u32) -> bool {
    var i: usize = 0
    while i < m.annot.len() {
        let n = (m.annot[i] >> 16) as usize
        if (m.annot[i] & 0xFFFF) == OP_DECORATE && m.annot[i + 1] == target && m.annot[i + 2] == DECO_ARRAY_STRIDE {
            return true
        }
        i += if n == 0 { 1 } else { n }
    }
    false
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
fn is_mat(l: &Lanes, k: u16) -> bool {
    match l.types[k as usize].t {
        T.Mat(_, _) => true,
        _ => false,
    }
}

// ---- small helpers ---------------------------------------------------------------------

#[comptime]
fn emit(c: &mut Cx, opcode: u32, rtype: u32, ops: &[u32]) -> u32 { op(&mut c.m, opcode, rtype, ops) }

#[comptime]
fn emit_void(c: &mut Cx, opcode: u32, ops: &[u32]) { op_void(&mut c.m, opcode, ops) }

// A float operation that may not be fused or reassociated.
#[comptime]
fn fop(c: &mut Cx, opcode: u32, rtype: u32, ops: &[u32]) -> u32 {
    let r = emit(c, opcode, rtype, ops)
    decorate(&mut c.m, r, DECO_NO_CONTRACTION, &[])
    r
}

// ---- exact float arithmetic (docs/gpu.md §4.3) -------------------------------------------

// f32, or a vector of n of them, as SPIR-V types.
#[comptime]
fn fvec(c: &mut Cx, n: u32) -> u32 {
    let f = t_f32(&mut c.m)
    if n > 1 { t_vec(&mut c.m, f, n) } else { f }
}

// The bool type a comparison of n lanes gives.
#[comptime]
fn bvec(c: &mut Cx, n: u32) -> u32 {
    let b = t_bool(&mut c.m)
    if n > 1 { t_vec(&mut c.m, b, n) } else { b }
}

// a * b of n floats, exact: NoContraction (never fused into a multiply and
// add), and a zero product with its sign. MoltenVK writes a NoContraction
// product as fma(a, b, 0), which gives +0 where the product is -0: where
// the exact product is zero, the plain product's (an operand of a select
// alone, nothing can fuse it) is taken.
#[comptime]
fn fmul(c: &mut Cx, n: u32, a: u32, b: u32) -> u32 {
    let t = fvec(c, n)
    let r = fop(c, OP_F_MUL, t, &[a, b])
    let z = emit(c, OP_F_MUL, t, &[a, b])
    var zero = c_f32(&mut c.m, 0)
    if n > 1 {
        var parts: [u32; ..4] = []
        for _ in 0..n {
            parts.push(zero)
        }
        zero = c_composite(&mut c.m, t, &parts)
    }
    let ct = bvec(c, n)
    let e = emit(c, OP_F_ORD_EQUAL, ct, &[r, zero])
    emit(c, OP_SELECT, t, &[e, z, r])
}

// A sum of products a[i] * b[i] of floats, left to right, each an
// operation of its own: the CPU-lanes engine's order (dot, the matrix
// products).
#[comptime]
fn sum_products(c: &mut Cx, a: &[u32], b: &[u32]) -> u32 {
    let f = t_f32(&mut c.m)
    var acc: u32 = 0
    for i in 0..a.len() {
        let p = fmul(c, 1, a[i], b[i])
        acc = if i == 0 { p } else { fop(c, OP_F_ADD, f, &[acc, p]) }
    }
    acc
}

// The n lanes of a vector of floats.
#[comptime]
fn lanes_f(c: &mut Cx, v: u32, n: u32) -> [u32; ..4] {
    let f = t_f32(&mut c.m)
    var r: [u32; ..4] = []
    for i in 0..n {
        r.push(emit(c, OP_COMPOSITE_EXTRACT, f, &[v, i]))
    }
    r
}

// mat x vec, mat x mat, mat x f32 (column-major), written out as the CPU
// engine sums them: result column j, row r = the sum over k of a[k][r] *
// b[j][k] (a vector's lane k for b[j][k]).
#[comptime]
fn matmul(c: &mut Cx, l: &Lanes, a: u32, b: u32, ka: u16, kb: u16, t: u32) -> u32 {
    let (n, m) = mat_dims(l, ka)
    let (bn, _) = mat_dims(l, kb)
    let f = t_f32(&mut c.m)
    let col = fvec(c, m)
    var cols: [u32; ..4] = []
    if bn == 0 && lanes_of(l, kb) == 1 {
        // mat x f32: each element times it
        for j in 0..n {
            var rows: [u32; ..4] = []
            for r in 0..m {
                let x = emit(c, OP_COMPOSITE_EXTRACT, f, &[a, j, r])
                rows.push(fmul(c, 1, x, b))
            }
            cols.push(emit(c, OP_COMPOSITE_CONSTRUCT, col, &rows))
        }
        return emit(c, OP_COMPOSITE_CONSTRUCT, t, &cols)
    }
    let bcols = if bn > 0 { bn } else { 1 }
    for j in 0..bcols {
        var rows: [u32; ..4] = []
        for r in 0..m {
            var xs: [u32; ..4] = []
            var ys: [u32; ..4] = []
            for k in 0..n {
                xs.push(emit(c, OP_COMPOSITE_EXTRACT, f, &[a, k, r]))
                ys.push(if bn > 0 { emit(c, OP_COMPOSITE_EXTRACT, f, &[b, j, k]) } else { emit(c, OP_COMPOSITE_EXTRACT, f, &[b, k]) })
            }
            rows.push(sum_products(c, &xs, &ys))
        }
        if bn == 0 {
            return emit(c, OP_COMPOSITE_CONSTRUCT, t, &rows)
        }
        cols.push(emit(c, OP_COMPOSITE_CONSTRUCT, col, &rows))
    }
    emit(c, OP_COMPOSITE_CONSTRUCT, t, &cols)
}

#[comptime]
fn mat_dims(l: &Lanes, k: u16) -> (u32, u32) {
    match l.types[k as usize].t {
        T.Mat(n, m) => (n as u32, m as u32),
        _ => (0, 0),
    }
}

// a < b ? a : b (lt) or a > b ? a : b, as the CPU engine selects: a NaN
// compares false (min, max, clamp; docs/shader.md §7.5).
#[comptime]
fn pick(c: &mut Cx, l: &Lanes, k: u16, t: u32, a: u32, b: u32, lt: bool) -> u32 {
    let s = scalar_of(l, k)
    let ct = bvec(c, lanes_of(l, k))
    let opc = if s == Scalar.F32 {
        if lt { OP_F_ORD_LESS_THAN } else { OP_F_ORD_GREATER_THAN }
    } else if s == Scalar.I32 {
        if lt { OP_S_LESS_THAN } else { OP_S_GREATER_THAN }
    } else {
        if lt { OP_U_LESS_THAN } else { OP_U_GREATER_THAN }
    }
    let e = emit(c, opc, ct, &[a, b])
    emit(c, OP_SELECT, t, &[e, a, b])
}

#[comptime]
fn begin(c: &mut Cx, l: u32) {
    label(&mut c.m, l)
    c.cur = l
    c.dead = false
}

#[comptime]
fn branch(c: &mut Cx, to: u32) {
    if !c.dead {
        emit_void(c, OP_BRANCH, &[to])
    }
}

// A constant of type k (a scalar, or splatted to its vector) of the bits b.
#[comptime]
fn konst(c: &mut Cx, l: &Lanes, k: u16, b: u32, sp: Span) -> u32 {
    let s = scalar_of(l, k)
    let one = match s {
        Scalar.F32 => c_f32(&mut c.m, b),
        Scalar.I32 => c_i32(&mut c.m, b),
        Scalar.Bool => c_bool(&mut c.m, b != 0),
        _ => c_u32(&mut c.m, b),
    }
    let n = lanes_of(l, k)
    if n == 1 {
        return one
    }
    let t = ty(c, l, k, sp)
    var parts: [u32; ..4] = []
    for _ in 0..n {
        parts.push(one)
    }
    c_composite(&mut c.m, t, &parts)
}

// The pointer type of storage class sc to lane type k.
#[comptime]
fn ptr_ty(c: &mut Cx, l: &Lanes, sc: u32, k: u16, sp: Span) -> u32 {
    let t = ty(c, l, k, sp)
    t_ptr(&mut c.m, sc, t)
}

// ---- the stage's interface ----------------------------------------------------------------

#[comptime]
fn declare_bindings(c: &mut Cx, l: &Lanes, st: &Stage) {
    for b in 0..l.bindings.len() {
        c.bvar.push(0)
        c.bsc.push(0)
        let bd = l.bindings[b]
        let bit: u32 = 1 << (b as u32)
        if (st.reads | st.writes) & bit == 0 {
            continue
        }
        let writes = st.writes & bit != 0
        let r = match bd.kind {
            BindKind.Uniform => wrapped(c, l, &bd, SC_UNIFORM, false),
            BindKind.Push => wrapped(c, l, &bd, SC_PUSH_CONSTANT, false),
            BindKind.Storage => wrapped(c, l, &bd, SC_STORAGE_BUFFER, !writes),
            BindKind.Texture => {
                let t = image_ty(c, l, &bd)
                global(&mut c.m, SC_UNIFORM_CONSTANT, t)
            }
            BindKind.Sampler => {
                let t = t_sampler(&mut c.m)
                global(&mut c.m, SC_UNIFORM_CONSTANT, t)
            }
        }
        name(&mut c.m, r, &bd.name)
        if bd.kind != BindKind.Push {
            decorate(&mut c.m, r, DECO_DESCRIPTOR_SET, &[bd.set as u32])
            decorate(&mut c.m, r, DECO_BINDING, &[bd.slot as u32])
        }
        if bd.kind == BindKind.Texture && !bd.sampled && !writes {
            decorate(&mut c.m, r, DECO_NON_WRITABLE, &[])
        }
        c.bvar[b] = r
        c.bsc[b] = match bd.kind {
            BindKind.Uniform => SC_UNIFORM,
            BindKind.Push => SC_PUSH_CONSTANT,
            BindKind.Storage => SC_STORAGE_BUFFER,
            _ => SC_UNIFORM_CONSTANT,
        }
    }
}

// A buffer binding's variable: a Block struct whose one member is the
// binding's value (a uniform or push struct, a storage buffer's runtime
// array of elements).
#[comptime]
fn wrapped(c: &mut Cx, l: &Lanes, bd: &Binding, sc: u32, readonly: bool) -> u32 {
    let inner = ty(c, l, bd.ty, bd.sp)
    let blk = t_struct(&mut c.m, &[inner])
    decorate(&mut c.m, blk, DECO_BLOCK, &[])
    member_decorate(&mut c.m, blk, 0, DECO_OFFSET, &[0])
    if readonly {
        member_decorate(&mut c.m, blk, 0, DECO_NON_WRITABLE, &[])
    }
    if let T.Mat(_, _) = l.types[bd.ty as usize].t {
        member_decorate(&mut c.m, blk, 0, DECO_COL_MAJOR, &[])
        member_decorate(&mut c.m, blk, 0, DECO_MATRIX_STRIDE, &[l.types[bd.ty as usize].stride])
    }
    global(&mut c.m, sc, blk)
}

// A texture's image type: sampled (sample) or storage (read, write) with
// its format.
#[comptime]
fn image_ty(c: &mut Cx, l: &Lanes, bd: &Binding) -> u32 {
    let f = match l.types[bd.ty as usize].t {
        T.Texture(f) => f,
        _ => Format.F32x4,
    }
    let fl = t_f32(&mut c.m)
    let u = t_u32(&mut c.m)
    let comp = if f == Format.U32 { u } else { fl }
    if bd.sampled {
        return t_image(&mut c.m, comp, 1, FORMAT_UNKNOWN)
    }
    let fmt = match f {
        Format.F32x4 => FORMAT_RGBA32F,
        Format.U8x4 => FORMAT_RGBA8,
        Format.F32 => FORMAT_R32F,
        Format.U32 => FORMAT_R32UI,
    }
    t_image(&mut c.m, comp, 2, fmt)
}

#[comptime]
fn input(c: &mut Cx, t: u32) -> u32 {
    let v = global(&mut c.m, SC_INPUT, t)
    c.iface.push(v)
    v
}

#[comptime]
fn output(c: &mut Cx, t: u32) -> u32 {
    let v = global(&mut c.m, SC_OUTPUT, t)
    c.iface.push(v)
    v
}

// The stage's inputs and outputs, declared; the inputs' values are loaded
// at the entry (load_params).
#[comptime]
fn declare_io(c: &mut Cx, l: &Lanes, st: &Stage) -> [u32; ..16] {
    var vars: [u32; ..16] = []
    for p in st.params.first..st.params.first + st.params.len {
        let pr = l.params[p as usize]
        let t = ty(c, l, pr.ty, pr.sp)
        let v = match pr.builtin {
            Builtin.Id => builtin_vec3(c, BUILTIN_GLOBAL_INVOCATION_ID),
            Builtin.LocalId => builtin_vec3(c, BUILTIN_LOCAL_INVOCATION_ID),
            Builtin.WorkgroupId => builtin_vec3(c, BUILTIN_WORKGROUP_ID),
            Builtin.Instance => {
                let v = input(c, t)
                decorate(&mut c.m, v, DECO_BUILTIN, &[BUILTIN_INSTANCE_INDEX])
                v
            }
            Builtin.Vertex => {
                let v = input(c, t)
                decorate(&mut c.m, v, DECO_BUILTIN, &[BUILTIN_VERTEX_INDEX])
                v
            }
            Builtin.Pixel => {
                let v = input(c, t)
                decorate(&mut c.m, v, DECO_BUILTIN, &[BUILTIN_FRAG_COORD])
                v
            }
            Builtin.Varying => {
                let v = input(c, t)
                name(&mut c.m, v, &pr.name)
                decorate(&mut c.m, v, DECO_LOCATION, &[pr.location as u32])
                if scalar_of(l, pr.ty) != Scalar.F32 {
                    decorate(&mut c.m, v, DECO_FLAT, &[])
                }
                v
            }
        }
        vars.push(v)
    }
    let f = t_f32(&mut c.m)
    let v4 = t_vec(&mut c.m, f, 4)
    if st.kind == StageKind.Vertex {
        c.pos_out = output(c, v4)
        decorate(&mut c.m, c.pos_out, DECO_BUILTIN, &[BUILTIN_POSITION])
        c.psize_out = output(c, f)
        decorate(&mut c.m, c.psize_out, DECO_BUILTIN, &[BUILTIN_POINT_SIZE])
        for k in 0..l.varyings.len() {
            c.vary_out.push(0)
            if st.outs & (1 << (k as u32)) != 0 {
                let vy = l.varyings[k]
                let t = ty(c, l, vy.ty, vy.sp)
                let v = output(c, t)
                name(&mut c.m, v, &vy.name)
                decorate(&mut c.m, v, DECO_LOCATION, &[k as u32])
                if scalar_of(l, vy.ty) != Scalar.F32 {
                    decorate(&mut c.m, v, DECO_FLAT, &[])
                }
                c.vary_out[k] = v
            }
        }
    } else if st.kind == StageKind.Fragment {
        c.pos_out = output(c, v4)
        decorate(&mut c.m, c.pos_out, DECO_LOCATION, &[0])
    }
    vars
}

#[comptime]
fn builtin_vec3(c: &mut Cx, b: u32) -> u32 {
    let u = t_u32(&mut c.m)
    let v3 = t_vec(&mut c.m, u, 3)
    let v = input(c, v3)
    decorate(&mut c.m, v, DECO_BUILTIN, &[b])
    v
}

#[comptime]
fn load_params(c: &mut Cx, l: &Lanes, st: &Stage, vars: &[u32; ..16]) {
    while c.pval.len() < l.params.len() {
        c.pval.push(0)
    }
    var k: usize = 0
    for p in st.params.first..st.params.first + st.params.len {
        let pr = l.params[p as usize]
        let v = vars[k]
        k += 1
        let t = ty(c, l, pr.ty, pr.sp)
        let val = match pr.builtin {
            Builtin.Id => x_of(c, v),
            Builtin.LocalId => x_of(c, v),
            Builtin.WorkgroupId => x_of(c, v),
            _ => emit(c, OP_LOAD, t, &[v]),
        }
        c.pval[p as usize] = val
    }
}

// The x of a built-in uvec3.
#[comptime]
fn x_of(c: &mut Cx, v: u32) -> u32 {
    let u = t_u32(&mut c.m)
    let pin = t_ptr(&mut c.m, SC_INPUT, u)
    let c0 = c_u32(&mut c.m, 0)
    let p = emit(c, OP_ACCESS_CHAIN, pin, &[v, c0])
    emit(c, OP_LOAD, u, &[p])
}

// ---- places ----------------------------------------------------------------------------

// A place: its pointer and its storage class.
struct Ptr {
    p: u32,
    sc: u32,
}

#[comptime]
fn ptr_bad(l: &Lanes, e: u16) -> never {
    fail(l.exprs[e as usize].sp, &msg("engine 'spirv': this expression is not a place"))
}

// The pointer to the place e (a var, a field, a lane, an element of a
// local array or of a storage buffer); none when e is no place in memory.
#[comptime]
fn place(c: &mut Cx, l: &Lanes, e: u16) -> Option<Ptr> {
    let x = l.exprs[e as usize]
    match x.e {
        E.Local(k) => {
            if (k as usize) < c.lvar.len() && c.lvar[k as usize] != 0 {
                Some(Ptr { p: c.lvar[k as usize], sc: SC_FUNCTION })
            } else {
                None
            }
        }
        E.Bind(b) => {
            let v = c.bvar[b as usize]
            if v == 0 {
                return None
            }
            let bd = l.bindings[b as usize]
            if bd.kind == BindKind.Texture || bd.kind == BindKind.Sampler {
                return None
            }
            // the Block's member: the value, or the runtime array
            let sc = c.bsc[b as usize]
            let pt = ptr_ty(c, l, sc, bd.ty, x.sp)
            let c0 = c_u32(&mut c.m, 0)
            Some(Ptr { p: emit(c, OP_ACCESS_CHAIN, pt, &[v, c0]), sc: sc })
        }
        E.Field(base, f) => {
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            let idx = field_index(l, l.exprs[base as usize].ty, f)
            let pt = ptr_ty(c, l, bp.sc, x.ty, x.sp)
            let ci = c_u32(&mut c.m, idx)
            Some(Ptr { p: emit(c, OP_ACCESS_CHAIN, pt, &[bp.p, ci]), sc: bp.sc })
        }
        E.Index(base, i) => {
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            let iv = value(c, l, i)
            let pt = ptr_ty(c, l, bp.sc, x.ty, x.sp)
            Some(Ptr { p: emit(c, OP_ACCESS_CHAIN, pt, &[bp.p, iv]), sc: bp.sc })
        }
        E.Swizzle(base, n, sel) => {
            if n != 1 {
                return None
            }
            let bp = match place(c, l, base) {
                Some(b) => b,
                None => return None,
            }
            let pt = ptr_ty(c, l, bp.sc, x.ty, x.sp)
            let ci = c_u32(&mut c.m, (sel & 3) as u32)
            Some(Ptr { p: emit(c, OP_ACCESS_CHAIN, pt, &[bp.p, ci]), sc: bp.sc })
        }
        _ => None,
    }
}

// Field f's position among its struct's fields.
#[comptime]
fn field_index(l: &Lanes, sty: u16, f: u16) -> u32 {
    match l.types[sty as usize].t {
        T.Struct(s) => (f - l.structs[s as usize].fields.first) as u32,
        _ => 0,
    }
}

// ---- values ----------------------------------------------------------------------------

#[comptime]
fn value(c: &mut Cx, l: &Lanes, e: u16) -> u32 {
    let x = l.exprs[e as usize]
    let t = ty(c, l, x.ty, x.sp)
    match x.e {
        E.Lit(k) => konst(c, l, x.ty, l.lits[k as usize].bits as u32, x.sp),
        E.Local(k) => {
            if (k as usize) < c.lvar.len() && c.lvar[k as usize] != 0 {
                emit(c, OP_LOAD, t, &[c.lvar[k as usize]])
            } else {
                c.lval[k as usize]
            }
        }
        E.Param(k) => c.pval[k as usize],
        E.Bind(b) => {
            let p = place(c, l, e)
            match p {
                Some(pp) => emit(c, OP_LOAD, t, &[pp.p]),
                None => {
                    // a texture or sampler: its variable's value
                    emit(c, OP_LOAD, t, &[c.bvar[b as usize]])
                }
            }
        }
        E.Field(base, f) => {
            if let Some(pp) = place(c, l, e) {
                return emit(c, OP_LOAD, t, &[pp.p])
            }
            let bv = value(c, l, base)
            emit(c, OP_COMPOSITE_EXTRACT, t, &[bv, field_index(l, l.exprs[base as usize].ty, f)])
        }
        E.Index(base, i) => {
            if let Some(pp) = place(c, l, e) {
                return emit(c, OP_LOAD, t, &[pp.p])
            }
            let bx = l.exprs[base as usize]
            if let E.Lit(k) = l.exprs[i as usize].e {
                let bv = value(c, l, base)
                return emit(c, OP_COMPOSITE_EXTRACT, t, &[bv, l.lits[k as usize].bits as u32])
            }
            if let T.Vec(_, _) = l.types[bx.ty as usize].t {
                let bv = value(c, l, base)
                let iv = value(c, l, i)
                return emit(c, OP_VECTOR_EXTRACT_DYNAMIC, t, &[bv, iv])
            }
            // an array or matrix value indexed at run time: through a
            // Function variable
            let bt = ty(c, l, bx.ty, bx.sp)
            let tmp = local(&mut c.m, bt)
            let bv = value(c, l, base)
            emit_void(c, OP_STORE, &[tmp, bv])
            let iv = value(c, l, i)
            let pt = t_ptr(&mut c.m, SC_FUNCTION, t)
            let p = emit(c, OP_ACCESS_CHAIN, pt, &[tmp, iv])
            emit(c, OP_LOAD, t, &[p])
        }
        E.Swizzle(base, n, sel) => {
            let bv = value(c, l, base)
            if n == 1 {
                return emit(c, OP_COMPOSITE_EXTRACT, t, &[bv, (sel & 3) as u32])
            }
            var ops: [u32; ..6] = [bv, bv]
            for j in 0..n {
                ops.push(((sel >> (2 * j)) & 3) as u32)
            }
            emit(c, OP_VECTOR_SHUFFLE, t, &ops)
        }
        E.Len(b) => {
            let u = t_u32(&mut c.m)
            emit(c, OP_ARRAY_LENGTH, u, &[c.bvar[b as usize], 0])
        }
        E.Unary(op, a) => unary(c, l, op, a, x.ty, t),
        E.Binary(op, a, b) => {
            if op == Bin.LAnd || op == Bin.LOr {
                return logical(c, l, op, a, b, t)
            }
            let av = value(c, l, a)
            let bv = value(c, l, b)
            binary(c, l, op, av, bv, l.exprs[a as usize].ty, l.exprs[b as usize].ty, t, x.sp)
        }
        E.Convert(a) => convert(c, l, a, x.ty, t),
        E.Splat(a) => {
            let av = value(c, l, a)
            var ops: [u32; ..4] = []
            for _ in 0..lanes_of(l, x.ty) {
                ops.push(av)
            }
            emit(c, OP_COMPOSITE_CONSTRUCT, t, &ops)
        }
        E.Construct(r) => {
            var ops: [u32; ..64] = []
            for k in r.first..r.first + r.len {
                ops.push(value(c, l, l.args[k as usize]))
            }
            emit(c, OP_COMPOSITE_CONSTRUCT, t, &ops)
        }
        E.Call(f, r) => call(c, l, f, r, x.ty, t, x.sp),
        E.Position(_) => fail(x.sp, &msg("a Position is returned, not used as a value")),
    }
}

#[comptime]
fn unary(c: &mut Cx, l: &Lanes, op: Un, a: u16, k: u16, t: u32) -> u32 {
    let av = value(c, l, a)
    match op {
        Un.Neg => {
            if scalar_of(l, k) == Scalar.F32 {
                emit(c, OP_F_NEGATE, t, &[av])
            } else {
                emit(c, OP_S_NEGATE, t, &[av])
            }
        }
        Un.Not => emit(c, OP_LOGICAL_NOT, t, &[av]),
        Un.Inv => emit(c, OP_NOT, t, &[av]),
    }
}

// a && b, a || b: b is evaluated only when it decides (Mote's rule), a
// branch and an OpPhi when b has an effect (an atomic_add), else one
// instruction.
#[comptime]
fn logical(c: &mut Cx, l: &Lanes, op: Bin, a: u16, b: u16, t: u32) -> u32 {
    let av = value(c, l, a)
    if !effects(l, b) {
        let bv = value(c, l, b)
        return emit(c, if op == Bin.LAnd { OP_LOGICAL_AND } else { OP_LOGICAL_OR }, t, &[av, bv])
    }
    let start = c.cur
    let rhs = id(&mut c.m)
    let m = id(&mut c.m)
    emit_void(c, OP_SELECTION_MERGE, &[m, 0])
    if op == Bin.LAnd {
        emit_void(c, OP_BRANCH_CONDITIONAL, &[av, rhs, m])
    } else {
        emit_void(c, OP_BRANCH_CONDITIONAL, &[av, m, rhs])
    }
    begin(c, rhs)
    let bv = value(c, l, b)
    let end = c.cur
    emit_void(c, OP_BRANCH, &[m])
    begin(c, m)
    let short = c_bool(&mut c.m, op == Bin.LOr)
    emit(c, OP_PHI, t, &[short, start, bv, end])
}

// Whether evaluating e has an effect (an atomic_add or a texture write).
#[comptime]
fn effects(l: &Lanes, e: u16) -> bool {
    let x = l.exprs[e as usize]
    match x.e {
        E.Call(f, r) => {
            if f == Intr.AtomicAdd || f == Intr.Write {
                return true
            }
            for k in r.first..r.first + r.len {
                if effects(l, l.args[k as usize]) {
                    return true
                }
            }
            false
        }
        E.Field(a, _) => effects(l, a),
        E.Swizzle(a, _, _) => effects(l, a),
        E.Index(a, b) => effects(l, a) || effects(l, b),
        E.Unary(_, a) => effects(l, a),
        E.Binary(_, a, b) => effects(l, a) || effects(l, b),
        E.Convert(a) => effects(l, a),
        E.Splat(a) => effects(l, a),
        E.Construct(r) => {
            for k in r.first..r.first + r.len {
                if effects(l, l.args[k as usize]) {
                    return true
                }
            }
            false
        }
        _ => false,
    }
}

// a op b of operand types ka, kb into type t (docs/shader.md §7.1: integers
// wrap, / and % by zero give 0, shifts count modulo 32, floats are not
// contracted).
#[comptime]
fn binary(c: &mut Cx, l: &Lanes, op: Bin, a: u32, b: u32, ka: u16, kb: u16, t: u32, sp: Span) -> u32 {
    let s = scalar_of(l, ka)
    let fl = s == Scalar.F32
    let sg = s == Scalar.I32
    let bl = s == Scalar.Bool
    match op {
        Bin.Add => if fl { fop(c, OP_F_ADD, t, &[a, b]) } else { emit(c, OP_I_ADD, t, &[a, b]) },
        Bin.Sub => if fl { fop(c, OP_F_SUB, t, &[a, b]) } else { emit(c, OP_I_SUB, t, &[a, b]) },
        Bin.Mul => {
            if is_mat(l, ka) {
                matmul(c, l, a, b, ka, kb, t)
            } else if fl {
                fmul(c, lanes_of(l, ka), a, b)
            } else {
                emit(c, OP_I_MUL, t, &[a, b])
            }
        }
        Bin.Div => if fl { fop(c, OP_F_DIV, t, &[a, b]) } else { int_div(c, l, ka, a, b, t, sg, true, sp) },
        Bin.Rem => int_div(c, l, ka, a, b, t, sg, false, sp),
        Bin.And => emit(c, OP_BITWISE_AND, t, &[a, b]),
        Bin.Or => emit(c, OP_BITWISE_OR, t, &[a, b]),
        Bin.Xor => emit(c, OP_BITWISE_XOR, t, &[a, b]),
        Bin.Shl => {
            let n = shift_count(c, l, kb, b, sp)
            emit(c, OP_SHIFT_LEFT_LOGICAL, t, &[a, n])
        }
        Bin.Shr => {
            let n = shift_count(c, l, kb, b, sp)
            emit(c, if sg { OP_SHIFT_RIGHT_ARITHMETIC } else { OP_SHIFT_RIGHT_LOGICAL }, t, &[a, n])
        }
        Bin.Eq => emit(c, if fl { OP_F_ORD_EQUAL } else if bl { OP_LOGICAL_EQUAL } else { OP_I_EQUAL }, t, &[a, b]),
        Bin.Ne => emit(c, if fl { OP_F_UNORD_NOT_EQUAL } else if bl { OP_LOGICAL_NOT_EQUAL } else { OP_I_NOT_EQUAL }, t, &[a, b]),
        Bin.Lt => emit(c, if fl { OP_F_ORD_LESS_THAN } else if sg { OP_S_LESS_THAN } else { OP_U_LESS_THAN }, t, &[a, b]),
        Bin.Le => emit(c, if fl { OP_F_ORD_LESS_THAN_EQUAL } else if sg { OP_S_LESS_THAN_EQUAL } else { OP_U_LESS_THAN_EQUAL }, t, &[a, b]),
        Bin.Gt => emit(c, if fl { OP_F_ORD_GREATER_THAN } else if sg { OP_S_GREATER_THAN } else { OP_U_GREATER_THAN }, t, &[a, b]),
        Bin.Ge => emit(c, if fl { OP_F_ORD_GREATER_THAN_EQUAL } else if sg { OP_S_GREATER_THAN_EQUAL } else { OP_U_GREATER_THAN_EQUAL }, t, &[a, b]),
        Bin.LAnd => emit(c, OP_LOGICAL_AND, t, &[a, b]),
        Bin.LOr => emit(c, OP_LOGICAL_OR, t, &[a, b]),
    }
}

// A shift's count modulo 32.
#[comptime]
fn shift_count(c: &mut Cx, l: &Lanes, kb: u16, b: u32, sp: Span) -> u32 {
    let tb = ty(c, l, kb, sp)
    let m = konst(c, l, kb, 31, sp)
    emit(c, OP_BITWISE_AND, tb, &[b, m])
}

// Integer / or %: 0 where b is 0; a signed quotient by -1 is -a (wrapping:
// the minimum stays itself) and the remainder 0, where SPIR-V's are
// undefined.
#[comptime]
fn int_div(c: &mut Cx, l: &Lanes, k: u16, a: u32, b: u32, t: u32, signed: bool, div: bool, sp: Span) -> u32 {
    let n = lanes_of(l, k)
    let bt = t_bool(&mut c.m)
    let cond_t = if n > 1 { t_vec(&mut c.m, bt, n) } else { bt }
    let zero = konst(c, l, k, 0, sp)
    let one = konst(c, l, k, 1, sp)
    let is0 = emit(c, OP_I_EQUAL, cond_t, &[b, zero])
    if !signed {
        let safe = emit(c, OP_SELECT, t, &[is0, one, b])
        let q = emit(c, if div { OP_U_DIV } else { OP_U_MOD }, t, &[a, safe])
        return emit(c, OP_SELECT, t, &[is0, zero, q])
    }
    let mone = konst(c, l, k, 0xFFFF_FFFF, sp)
    let ism1 = emit(c, OP_I_EQUAL, cond_t, &[b, mone])
    let odd = emit(c, OP_LOGICAL_OR, cond_t, &[is0, ism1])
    let safe = emit(c, OP_SELECT, t, &[odd, one, b])
    let q = emit(c, if div { OP_S_DIV } else { OP_S_REM }, t, &[a, safe])
    let by_m1 = if div { emit(c, OP_S_NEGATE, t, &[a]) } else { zero }
    let r = emit(c, OP_SELECT, t, &[ism1, by_m1, q])
    emit(c, OP_SELECT, t, &[is0, zero, r])
}

// `as` (docs/shader.md §7.4): f32 to an integer toward zero, saturating,
// NaN 0; an integer to f32 nearest; between i32 and u32 the bits; a bool
// 0 or 1.
#[comptime]
fn convert(c: &mut Cx, l: &Lanes, a: u16, k: u16, t: u32) -> u32 {
    let ka = l.exprs[a as usize].ty
    let sp = l.exprs[a as usize].sp
    let src_s = scalar_of(l, ka)
    let to = scalar_of(l, k)
    let v = value(c, l, a)
    if src_s == to {
        return v
    }
    if src_s == Scalar.Bool {
        let one = konst(c, l, k, if to == Scalar.F32 { 0x3F80_0000 } else { 1 }, sp)
        let zero = konst(c, l, k, 0, sp)
        return emit(c, OP_SELECT, t, &[v, one, zero])
    }
    if to == Scalar.F32 {
        return emit(c, if src_s == Scalar.I32 { OP_CONVERT_S_TO_F } else { OP_CONVERT_U_TO_F }, t, &[v])
    }
    if src_s == Scalar.F32 {
        let ft = ty(c, l, ka, sp)
        // the largest f32 below 2^31 and 2^32
        let lo = konst(c, l, ka, if to == Scalar.I32 { 0xCF00_0000 } else { 0 }, sp)
        let hi = konst(c, l, ka, if to == Scalar.I32 { 0x4EFF_FFFF } else { 0x4F7F_FFFF }, sp)
        let cl = ext(&mut c.m, ft, GLSL_NCLAMP, &[v, lo, hi])
        // 2^31 (2^32) and up saturate to the maximum, as Mote's `as`: the
        // clamp's bound converts to the largest f32 below it
        let n = lanes_of(l, ka)
        let bt = t_bool(&mut c.m)
        let cond_t = if n > 1 { t_vec(&mut c.m, bt, n) } else { bt }
        let top = konst(c, l, ka, if to == Scalar.I32 { 0x4F00_0000 } else { 0x4F80_0000 }, sp)
        let over = emit(c, OP_F_ORD_GREATER_THAN_EQUAL, cond_t, &[v, top])
        let max = konst(c, l, k, if to == Scalar.I32 { 0x7FFF_FFFF } else { 0xFFFF_FFFF }, sp)
        if to == Scalar.U32 {
            // NClamp of a NaN is its lower bound, 0
            let u = emit(c, OP_CONVERT_F_TO_U, t, &[cl])
            return emit(c, OP_SELECT, t, &[over, max, u])
        }
        let nan = emit(c, OP_IS_NAN, cond_t, &[v])
        let i = emit(c, OP_CONVERT_F_TO_S, t, &[cl])
        let sat = emit(c, OP_SELECT, t, &[over, max, i])
        let zero = konst(c, l, k, 0, sp)
        return emit(c, OP_SELECT, t, &[nan, zero, sat])
    }
    emit(c, OP_BITCAST, t, &[v])
}

// ---- intrinsics ----------------------------------------------------------------------------

#[comptime]
fn arg(l: &Lanes, r: Range, i: u16) -> u16 { l.args[(r.first + i) as usize] }

#[comptime]
fn call(c: &mut Cx, l: &Lanes, f: Intr, r: Range, k: u16, t: u32, sp: Span) -> u32 {
    let s = if r.len > 0 { scalar_of(l, l.exprs[arg(l, r, 0) as usize].ty) } else { Scalar.U32 }
    match f {
        // dot, length, normalize, cross and mix written out in the CPU-lanes
        // engine's order, each operation exact (a driver's OpDot or
        // GLSL.std.450 Length, Normalize, Cross, FMix may compute in
        // another order or precision: MoltenVK's fuse); min, max, clamp and
        // abs the CPU engine's selects (docs/gpu.md §4.3)
        Intr.Dot | Intr.Length | Intr.Normalize => {
            let a0 = arg(l, r, 0)
            let n = lanes_of(l, l.exprs[a0 as usize].ty)
            let a = value(c, l, a0)
            let b = if f == Intr.Dot { value(c, l, arg(l, r, 1)) } else { a }
            let xs = lanes_f(c, a, n)
            let ys = lanes_f(c, b, n)
            let d = sum_products(c, &xs, &ys)
            if f == Intr.Dot {
                return d
            }
            let fl = t_f32(&mut c.m)
            let len = ext(&mut c.m, fl, GLSL_SQRT, &[d])
            if f == Intr.Length {
                return len
            }
            var ops: [u32; ..4] = []
            for _ in 0..n {
                ops.push(len)
            }
            let lv = emit(c, OP_COMPOSITE_CONSTRUCT, t, &ops)
            fop(c, OP_F_DIV, t, &[a, lv])
        }
        Intr.Cross => {
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            let xa = lanes_f(c, a, 3)
            let xb = lanes_f(c, b, 3)
            let fl = t_f32(&mut c.m)
            var parts: [u32; ..3] = []
            for i in 0..3 {
                let x = (i + 1) % 3
                let y = (i + 2) % 3
                let p = fmul(c, 1, xa[x], xb[y])
                let q = fmul(c, 1, xa[y], xb[x])
                parts.push(fop(c, OP_F_SUB, fl, &[p, q]))
            }
            emit(c, OP_COMPOSITE_CONSTRUCT, t, &parts)
        }
        Intr.Mix => {
            // a + (b - a) * t, the weight splatted when a scalar
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            var w = value(c, l, arg(l, r, 2))
            let n = lanes_of(l, k)
            if n > 1 && lanes_of(l, l.exprs[arg(l, r, 2) as usize].ty) == 1 {
                var ops: [u32; ..4] = []
                for _ in 0..n {
                    ops.push(w)
                }
                w = emit(c, OP_COMPOSITE_CONSTRUCT, t, &ops)
            }
            let d = fop(c, OP_F_SUB, t, &[b, a])
            let p = fmul(c, n, d, w)
            fop(c, OP_F_ADD, t, &[a, p])
        }
        Intr.Sin => glsl1(c, l, r, t, GLSL_SIN, 1),
        Intr.Cos => glsl1(c, l, r, t, GLSL_COS, 1),
        Intr.Sqrt => glsl1(c, l, r, t, GLSL_SQRT, 1),
        Intr.Floor => glsl1(c, l, r, t, GLSL_FLOOR, 1),
        Intr.Abs => {
            // x < 0 ? -x : x (an i32's least value stays itself)
            let x = value(c, l, arg(l, r, 0))
            let zero = konst(c, l, k, 0, sp)
            let ct = bvec(c, lanes_of(l, k))
            let neg = if s == Scalar.F32 { emit(c, OP_F_NEGATE, t, &[x]) } else { emit(c, OP_S_NEGATE, t, &[x]) }
            let lt = emit(c, if s == Scalar.F32 { OP_F_ORD_LESS_THAN } else { OP_S_LESS_THAN }, ct, &[x, zero])
            emit(c, OP_SELECT, t, &[lt, neg, x])
        }
        Intr.Min | Intr.Max => {
            let a = value(c, l, arg(l, r, 0))
            let b = value(c, l, arg(l, r, 1))
            pick(c, l, k, t, a, b, f == Intr.Min)
        }
        Intr.Clamp => {
            // min(max(x, lo), hi), as the CPU engine
            let x = value(c, l, arg(l, r, 0))
            let lo = value(c, l, arg(l, r, 1))
            let hi = value(c, l, arg(l, r, 2))
            let m = pick(c, l, k, t, x, lo, false)
            pick(c, l, k, t, m, hi, true)
        }
        Intr.Sample => {
            let img = value(c, l, arg(l, r, 0))
            let smp = value(c, l, arg(l, r, 1))
            let uv = value(c, l, arg(l, r, 2))
            let it = ty(c, l, l.exprs[arg(l, r, 0) as usize].ty, sp)
            let sit = t_sampled_image(&mut c.m, it)
            let si = emit(c, OP_SAMPLED_IMAGE, sit, &[img, smp])
            if c.kind == StageKind.Fragment {
                emit(c, OP_IMAGE_SAMPLE_IMPLICIT_LOD, t, &[si, uv])
            } else {
                // no derivatives outside a fragment stage: level 0
                let zero = c_f32(&mut c.m, 0)
                emit(c, OP_IMAGE_SAMPLE_EXPLICIT_LOD, t, &[si, uv, 2, zero])
            }
        }
        Intr.Read => {
            let img = value(c, l, arg(l, r, 0))
            let co = value(c, l, arg(l, r, 1))
            let n = lanes_of(l, k)
            if n == 4 {
                return emit(c, OP_IMAGE_READ, t, &[img, co])
            }
            // a one-channel format: the texel's first component
            let v4 = t_vec(&mut c.m, t, 4)
            let texel = emit(c, OP_IMAGE_READ, v4, &[img, co])
            emit(c, OP_COMPOSITE_EXTRACT, t, &[texel, 0])
        }
        Intr.Write => {
            let img = value(c, l, arg(l, r, 0))
            let co = value(c, l, arg(l, r, 1))
            let vk = l.exprs[arg(l, r, 2) as usize].ty
            var v = value(c, l, arg(l, r, 2))
            if lanes_of(l, vk) == 1 {
                let et = ty(c, l, vk, sp)
                let v4 = t_vec(&mut c.m, et, 4)
                v = emit(c, OP_COMPOSITE_CONSTRUCT, v4, &[v, v, v, v])
            }
            emit_void(c, OP_IMAGE_WRITE, &[img, co, v])
            0
        }
        Intr.AtomicAdd => {
            let p = match place(c, l, arg(l, r, 0)) {
                Some(pp) => pp.p,
                None => ptr_bad(l, arg(l, r, 0)),
            }
            let v = value(c, l, arg(l, r, 1))
            let scope = c_u32(&mut c.m, SCOPE_DEVICE)
            let sem = c_u32(&mut c.m, 0)
            emit(c, OP_ATOMIC_I_ADD, t, &[p, scope, sem, v])
        }
        Intr.Barrier => {
            let wg = c_u32(&mut c.m, SCOPE_WORKGROUP)
            let sem = c_u32(&mut c.m, SEM_ACQUIRE_RELEASE | SEM_WORKGROUP_MEMORY | SEM_UNIFORM_MEMORY)
            emit_void(c, OP_CONTROL_BARRIER, &[wg, wg, sem])
            0
        }
        Intr.SubgroupSum => {
            capability(&mut c.m, CAP_GROUP_NON_UNIFORM)
            capability(&mut c.m, CAP_GROUP_NON_UNIFORM_ARITHMETIC)
            let x = value(c, l, arg(l, r, 0))
            let sg = c_u32(&mut c.m, SCOPE_SUBGROUP)
            emit(c, if s == Scalar.F32 { OP_GROUP_NON_UNIFORM_F_ADD } else { OP_GROUP_NON_UNIFORM_I_ADD }, t, &[sg, GROUP_REDUCE, x])
        }
    }
}

// A GLSL.std.450 instruction of the first n arguments.
#[comptime]
fn glsl1(c: &mut Cx, l: &Lanes, r: Range, t: u32, inst: u32, n: u16) -> u32 {
    var ops: [u32; ..3] = []
    for i in 0..n {
        ops.push(value(c, l, arg(l, r, i)))
    }
    let v = ext(&mut c.m, t, inst, &ops)
    decorate(&mut c.m, v, DECO_NO_CONTRACTION, &[])
    v
}

// ---- statements ---------------------------------------------------------------------------

#[comptime]
fn block(c: &mut Cx, l: &Lanes, b: Block) {
    for k in b.first..b.first + b.len {
        if c.dead {
            return
        }
        stmt(c, l, l.kids[k as usize])
    }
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
        None => ptr_bad(l, p),
    }
    let t = ty(c, l, x.ty, sp)
    var v = value(c, l, e)
    if compound {
        let old = value(c, l, p)
        v = binary(c, l, op, old, v, x.ty, l.exprs[e as usize].ty, t, sp)
    }
    let st = scalar_ty(&mut c.m, scalar_of(l, x.ty), sp)
    let pt = t_ptr(&mut c.m, bp.sc, st)
    for j in 0..n {
        let ci = c_u32(&mut c.m, ((sel >> (2 * j)) & 3) as u32)
        let lp = emit(c, OP_ACCESS_CHAIN, pt, &[bp.p, ci])
        let lv = emit(c, OP_COMPOSITE_EXTRACT, st, &[v, j as u32])
        emit_void(c, OP_STORE, &[lp, lv])
    }
    true
}

#[comptime]
fn stmt(c: &mut Cx, l: &Lanes, s: u16) {
    let st = l.stmts[s as usize]
    match st.s {
        S.Let(k, e) => {
            let lo = l.locals[k as usize]
            if lo.mutable {
                let t = ty(c, l, lo.ty, lo.sp)
                let v = local(&mut c.m, t)
                name(&mut c.m, v, &lo.name)
                c.lvar[k as usize] = v
                let val = value(c, l, e)
                emit_void(c, OP_STORE, &[v, val])
            } else {
                c.lval[k as usize] = value(c, l, e)
            }
        }
        S.Assign(p, e) => {
            if lanes_store(c, l, p, e, Bin.Add, false, st.sp) {
                return
            }
            let pp = match place(c, l, p) {
                Some(pp) => pp,
                None => ptr_bad(l, p),
            }
            let v = value(c, l, e)
            emit_void(c, OP_STORE, &[pp.p, v])
        }
        S.AssignOp(op, p, e) => {
            if lanes_store(c, l, p, e, op, true, st.sp) {
                return
            }
            let pp = match place(c, l, p) {
                Some(pp) => pp,
                None => ptr_bad(l, p),
            }
            let pk = l.exprs[p as usize].ty
            let t = ty(c, l, pk, st.sp)
            let old = emit(c, OP_LOAD, t, &[pp.p])
            let v = value(c, l, e)
            let r = binary(c, l, op, old, v, pk, l.exprs[e as usize].ty, t, st.sp)
            emit_void(c, OP_STORE, &[pp.p, r])
        }
        S.Eval(e) => {
            let _ = value(c, l, e)
        }
        S.If(cond, th, el) => {
            let cv = value(c, l, cond)
            let lt = id(&mut c.m)
            let le = if el.len > 0 { id(&mut c.m) } else { 0 }
            let m = id(&mut c.m)
            emit_void(c, OP_SELECTION_MERGE, &[m, 0])
            emit_void(c, OP_BRANCH_CONDITIONAL, &[cv, lt, if el.len > 0 { le } else { m }])
            begin(c, lt)
            block(c, l, th)
            let dead_t = c.dead
            branch(c, m)
            var dead_e = false
            if el.len > 0 {
                begin(c, le)
                block(c, l, el)
                dead_e = c.dead
                branch(c, m)
            }
            begin(c, m)
            if dead_t && dead_e {
                // no path reaches the merge block
                emit_void(c, OP_UNREACHABLE, &[])
                c.dead = true
            }
        }
        S.For(k, lo_e, hi_e, body) => {
            let lo = l.locals[k as usize]
            let t = ty(c, l, lo.ty, lo.sp)
            let signed = scalar_of(l, lo.ty) == Scalar.I32
            let v = local(&mut c.m, t)
            name(&mut c.m, v, &lo.name)
            c.lvar[k as usize] = v
            let fv = value(c, l, lo_e)
            emit_void(c, OP_STORE, &[v, fv])
            let tv = value(c, l, hi_e)    // the bounds, once, before the first pass
            let header = id(&mut c.m)
            let check = id(&mut c.m)
            let lbody = id(&mut c.m)
            let cont = id(&mut c.m)
            let m = id(&mut c.m)
            emit_void(c, OP_BRANCH, &[header])
            begin(c, header)
            emit_void(c, OP_LOOP_MERGE, &[m, cont, 0])
            emit_void(c, OP_BRANCH, &[check])
            begin(c, check)
            let i = emit(c, OP_LOAD, t, &[v])
            let bt = t_bool(&mut c.m)
            let more = emit(c, if signed { OP_S_LESS_THAN } else { OP_U_LESS_THAN }, bt, &[i, tv])
            emit_void(c, OP_BRANCH_CONDITIONAL, &[more, lbody, m])
            begin(c, lbody)
            c.merge.push(m)
            c.cont.push(cont)
            block(c, l, body)
            let _ = c.merge.pop()
            let _ = c.cont.pop()
            branch(c, cont)
            begin(c, cont)
            let i2 = emit(c, OP_LOAD, t, &[v])
            let one = konst(c, l, lo.ty, 1, st.sp)
            let n = emit(c, OP_I_ADD, t, &[i2, one])
            emit_void(c, OP_STORE, &[v, n])
            emit_void(c, OP_BRANCH, &[header])
            begin(c, m)
        }
        S.Match(e, arms) => {
            let ek = l.exprs[e as usize].ty
            var sel = value(c, l, e)
            if scalar_of(l, ek) == Scalar.Bool {
                let u = t_u32(&mut c.m)
                let one = c_u32(&mut c.m, 1)
                let zero = c_u32(&mut c.m, 0)
                sel = emit(c, OP_SELECT, u, &[sel, one, zero])
            }
            let m = id(&mut c.m)
            var labels: [u32; ..64] = []
            var def = m
            for a in arms.first..arms.first + arms.len {
                let lab = id(&mut c.m)
                labels.push(lab)
                if l.arms[a as usize].default {
                    def = lab
                }
            }
            var ops: [u32; ..260] = [sel, def]
            var k: usize = 0
            for a in arms.first..arms.first + arms.len {
                let arm = l.arms[a as usize]
                for p in arm.pats.first..arm.pats.first + arm.pats.len {
                    ops.push((l.pats[p as usize] & 0xFFFF_FFFF) as u32)
                    ops.push(labels[k])
                }
                k += 1
            }
            emit_void(c, OP_SELECTION_MERGE, &[m, 0])
            emit_void(c, OP_SWITCH, &ops)
            var all_dead = true
            k = 0
            for a in arms.first..arms.first + arms.len {
                begin(c, labels[k])
                block(c, l, l.arms[a as usize].body)
                if !c.dead {
                    all_dead = false
                }
                branch(c, m)
                k += 1
            }
            begin(c, m)
            if all_dead && def != m {
                emit_void(c, OP_UNREACHABLE, &[])
                c.dead = true
            }
        }
        S.Return(e) => {
            if e != NONE {
                result(c, l, e)
            }
            emit_void(c, OP_RETURN, &[])
            c.dead = true
        }
        S.Break => {
            let n = c.merge.len()
            emit_void(c, OP_BRANCH, &[c.merge[n - 1]])
            c.dead = true
        }
        S.Continue => {
            let n = c.cont.len()
            emit_void(c, OP_BRANCH, &[c.cont[n - 1]])
            c.dead = true
        }
    }
}

// A stage's result into its outputs: a vertex stage's Position (the clip
// position, then each varying it writes, in index order), a fragment
// stage's colour.
#[comptime]
fn result(c: &mut Cx, l: &Lanes, e: u16) {
    let x = l.exprs[e as usize]
    if let E.Position(r) = x.e {
        let clip = value(c, l, l.args[r.first as usize])
        emit_void(c, OP_STORE, &[c.pos_out, clip])
        let one = c_f32(&mut c.m, 0x3F80_0000)
        emit_void(c, OP_STORE, &[c.psize_out, one])
        var i: u16 = 1
        for k in 0..c.vary_out.len() {
            if c.vary_out[k] != 0 && i < r.len {
                let v = value(c, l, l.args[(r.first + i) as usize])
                emit_void(c, OP_STORE, &[c.vary_out[k], v])
                i += 1
            }
        }
        return
    }
    let v = value(c, l, e)
    emit_void(c, OP_STORE, &[c.pos_out, v])
}

// ---- a stage, a shader ---------------------------------------------------------------------

// Stage k of the shader as a SPIR-V module's words.
#[comptime]
pub fn lower_stage(l: &Lanes, k: u16) -> Words {
    let st = l.stages[k as usize]
    var c = Cx {
        m: new(),
        stage: k,
        kind: st.kind,
        tys: [],
        ptys: [],
        bvar: [],
        bsc: [],
        pval: [],
        lvar: [],
        lval: [],
        iface: [],
        pos_out: 0,
        psize_out: 0,
        vary_out: [],
        merge: [],
        cont: [],
        cur: 0,
        dead: false,
    }
    for _ in 0..l.locals.len() {
        c.lvar.push(0)
        c.lval.push(0)
    }
    let void = t_void(&mut c.m)
    let fnt = t_fn(&mut c.m, void, &[])
    declare_bindings(&mut c, l, &st)
    let vars = declare_io(&mut c, l, &st)
    let f = begin_fn(&mut c.m, void, fnt)
    name(&mut c.m, f, &st.name)
    c.cur = f + 1     // begin_fn's first label
    load_params(&mut c, l, &st, &vars)
    block(&mut c, l, st.body)
    if !c.dead {
        emit_void(&mut c, OP_RETURN, &[])
    }
    end_fn(&mut c.m)
    let model = match st.kind {
        StageKind.Compute => MODEL_GLCOMPUTE,
        StageKind.Vertex => MODEL_VERTEX,
        StageKind.Fragment => MODEL_FRAGMENT,
    }
    entry_point(&mut c.m, model, f, "main", &c.iface)
    if st.kind == StageKind.Compute {
        exec_mode(&mut c.m, f, MODE_LOCAL_SIZE, &[st.workgroup, 1, 1])
    } else if st.kind == StageKind.Fragment {
        exec_mode(&mut c.m, f, MODE_ORIGIN_UPPER_LEFT, &[])
    }
    let w = words(&c.m)
    // a capped array drops a push past its cap: a section (or the module)
    // that reached it is one that may have lost words (§3.4)
    if c.m.globals.len() == MAX_WORDS || c.m.code.len() == MAX_WORDS || c.m.annot.len() == MAX_WORDS ||
        c.m.debug.len() == MAX_WORDS || w.len() == MAX_WORDS {
        fail(st.sp, &msg("engine 'spirv': this stage's module is over MAX_WORDS = 32768 words (docs/gpu.md §3.4)"))
    }
    w
}
