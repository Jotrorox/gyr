// std.shader: the text of a shader's lane AST, as `mote check --shaders`
// prints it (docs/shader.md §6): its bindings and their places, its gpu
// structs at their std430 offsets, its varyings, and per stage its header
// and one line a statement,
//
//     @LINE:COL STATEMENT
//
// the position padded to 10, the statement indented two spaces a level,
// every conversion the parser made written out.

// What dump writes into; the compiler prints it.
pub type Text = [u8; ..65536]

#[comptime]
pub fn dump(h: &Header, l: &Lanes, out: &mut Text) {
    put_s(out, "shader ")
    put_s(out, &h.name)
    put_s(out, " @")
    put_pos(out, h.sp)
    put_s(out, "\n")
    for k in 0..l.bindings.len() {
        put_binding(out, l, k)
    }
    for k in 0..l.structs.len() {
        let s = l.structs[k]
        put_s(out, "  struct ")
        put_s(out, &s.name)
        put_s(out, " gpu: ")
        put_d(out, s.size as u64)
        put_s(out, " bytes, align ")
        put_d(out, s.align as u64)
        put_s(out, "\n")
        for i in 0..s.fields.len {
            let f = l.fields[(s.fields.first + i) as usize]
            put_right(out, f.offset as u64, 10)
            put_s(out, "  ")
            put_s(out, &f.name)
            put_s(out, ": ")
            put_ty(out, l, f.ty)
            put_s(out, "\n")
        }
    }
    for v in 0..l.varyings.len() {
        put_s(out, "  varying ")
        put_d(out, v as u64)
        put_s(out, " ")
        put_s(out, &l.varyings[v].name)
        put_s(out, ": ")
        put_ty(out, l, l.varyings[v].ty)
        put_s(out, "\n")
    }
    for s in 0..l.stages.len() {
        put_stage(out, l, s)
    }
}

#[comptime]
fn put_s(o: &mut Text, s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

#[comptime]
fn put_d(o: &mut Text, v: u64) {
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
        o.push(d[i])
    }
}

// v as a two's complement number of `bits` bits (0: unsigned).
#[comptime]
fn put_signed(o: &mut Text, v: u64, bits: u32) {
    if bits != 0 && (v >> (bits - 1)) & 1 == 1 {
        o.push(b'-')
        put_d(o, (1 << (bits as u64)) - v)
        return
    }
    put_d(o, v)
}

#[comptime]
fn put_right(o: &mut Text, v: u64, w: usize) {
    var n: usize = 1
    var x = v
    while x >= 10 {
        x = x / 10
        n += 1
    }
    for _ in n..w {
        o.push(b' ')
    }
    put_d(o, v)
}

#[comptime]
fn put_pos(o: &mut Text, sp: Span) {
    put_d(o, sp.line as u64)
    o.push(b':')
    put_d(o, sp.col as u64)
}

// Pads the line from column `from` (its length then) to column w.
#[comptime]
fn pad_to(o: &mut Text, mark: usize, w: usize) {
    var n = o.len() - mark
    if n >= w {
        o.push(b' ')
        return
    }
    while n < w {
        o.push(b' ')
        n += 1
    }
}

#[comptime]
fn put_sc(o: &mut Text, s: Scalar) {
    match s {
        Scalar.Bool => put_s(o, "bool"),
        Scalar.I32 => put_s(o, "i32"),
        Scalar.U32 => put_s(o, "u32"),
        Scalar.F32 => put_s(o, "f32"),
        Scalar.Q(i, f) => {
            put_s(o, "q<")
            put_d(o, i as u64)
            put_s(o, ",")
            put_d(o, f as u64)
            put_s(o, ">")
        }
    }
}

#[comptime]
pub fn put_ty(o: &mut Text, l: &Lanes, ty: u16) {
    match l.types[ty as usize].t {
        T.Void => put_s(o, "()"),
        T.Scalar(s) => put_sc(o, s),
        T.Vec(s, n) => {
            put_s(o, "simd<")
            put_sc(o, s)
            put_s(o, ", ")
            put_d(o, n as u64)
            put_s(o, ">")
        }
        T.Mat(n, m) => {
            put_s(o, "mat<f32, ")
            put_d(o, n as u64)
            put_s(o, ", ")
            put_d(o, m as u64)
            put_s(o, ">")
        }
        T.Array(e, n) => {
            put_s(o, "[")
            put_ty(o, l, e)
            if n != 0 {
                put_s(o, "; ")
                put_d(o, n as u64)
            }
            put_s(o, "]")
        }
        T.Struct(k) => put_s(o, &l.structs[k as usize].name),
        T.Position => put_s(o, "Position"),
        T.Texture(f) => {
            put_s(o, "texture<")
            put_s(o, match f {
                Format.F32x4 => "f32x4",
                Format.U8x4 => "u8x4",
                Format.F32 => "f32",
                Format.U32 => "u32",
            })
            put_s(o, ">")
        }
        T.Sampler => put_s(o, "sampler"),
    }
}

#[comptime]
fn put_binding(o: &mut Text, l: &Lanes, k: usize) {
    let b = l.bindings[k]
    let mark = o.len()
    put_s(o, "  ")
    put_s(o, match b.kind {
        BindKind.Uniform => "uniform ",
        BindKind.Storage => "storage ",
        BindKind.Texture => "texture ",
        BindKind.Sampler => "sampler ",
        BindKind.Push => "push ",
    })
    put_s(o, &b.name)
    if b.kind != BindKind.Sampler {
        put_s(o, ": ")
        if b.kind == BindKind.Storage && !b.writable {
            put_s(o, "&")
        }
        put_ty(o, l, b.ty)
    }
    pad_to(o, mark, 45)
    if b.kind == BindKind.Push {
        put_s(o, "push constants 0..")
        put_d(o, l.types[b.ty as usize].size as u64)
    } else {
        put_s(o, "set ")
        put_d(o, b.set as u64)
        put_s(o, " binding ")
        put_d(o, b.slot as u64)
    }
    match l.types[b.ty as usize].t {
        T.Array(e, _) => {
            put_s(o, ", ")
            put_d(o, l.types[e as usize].size as u64)
            put_s(o, " bytes an element")
        }
        T.Struct(_) => {
            put_s(o, ", ")
            put_d(o, l.types[b.ty as usize].size as u64)
            put_s(o, " bytes")
        }
        _ => {}
    }
    if b.kind == BindKind.Texture {
        put_s(o, if b.sampled { ", sampled" } else { ", storage" })
    }
    var any = false
    for s in 0..l.stages.len() {
        let r = (l.stages[s].reads >> (k as u32)) & 1 == 1
        let w = (l.stages[s].writes >> (k as u32)) & 1 == 1
        if !r && !w {
            continue
        }
        put_s(o, if any { ", " } else { ", used by " })
        any = true
        put_s(o, &l.stages[s].name)
        put_s(o, if r && w { " (read, write)" } else if w { " (write)" } else { " (read)" })
    }
    if !any {
        put_s(o, ", unused")
    }
    put_s(o, "\n")
}

#[comptime]
fn put_stage(o: &mut Text, l: &Lanes, s: usize) {
    let st = l.stages[s]
    put_s(o, "  ")
    put_s(o, match st.kind {
        StageKind.Compute => "compute ",
        StageKind.Vertex => "vertex ",
        StageKind.Fragment => "fragment ",
    })
    put_s(o, &st.name)
    put_s(o, "(")
    for i in 0..st.params.len {
        let pm = l.params[(st.params.first + i) as usize]
        if i > 0 {
            put_s(o, ", ")
        }
        put_s(o, &pm.name)
        put_s(o, ": ")
        put_ty(o, l, pm.ty)
        put_s(o, " = ")
        match pm.builtin {
            Builtin.Varying => {
                put_s(o, "varying ")
                put_d(o, pm.location as u64)
            }
            Builtin.Id => put_s(o, "global id"),
            Builtin.LocalId => put_s(o, "local id"),
            Builtin.WorkgroupId => put_s(o, "workgroup id"),
            Builtin.Instance => put_s(o, "instance"),
            Builtin.Vertex => put_s(o, "vertex"),
            Builtin.Pixel => put_s(o, "pixel"),
        }
    }
    put_s(o, ")")
    if st.kind == StageKind.Compute {
        put_s(o, " workgroup ")
        put_d(o, st.workgroup as u64)
    } else {
        put_s(o, " -> ")
        put_ty(o, l, st.result)
    }
    put_s(o, " @")
    put_pos(o, st.sp)
    put_s(o, "\n")
    put_block(o, l, st.body, 0, st.outs)
}

#[comptime]
fn line_start(o: &mut Text, sp: Span, depth: usize) {
    let mark = o.len()
    put_s(o, "    @")
    put_pos(o, sp)
    pad_to(o, mark, 14)
    for _ in 0..depth {
        put_s(o, "  ")
    }
}

#[comptime]
fn put_block(o: &mut Text, l: &Lanes, b: Block, depth: usize, outs: u32) {
    for i in 0..b.len {
        put_stmt(o, l, l.kids[(b.first + i) as usize] as usize, depth, outs)
    }
}

#[comptime]
fn put_stmt(o: &mut Text, l: &Lanes, k: usize, depth: usize, outs: u32) {
    let st = l.stmts[k]
    line_start(o, st.sp, depth)
    match st.s {
        S.Let(v, e) => {
            let loc = l.locals[v as usize]
            put_s(o, if loc.mutable { "var " } else { "let " })
            put_s(o, &loc.name)
            put_s(o, ": ")
            put_ty(o, l, loc.ty)
            put_s(o, " = ")
            put_e(o, l, e, 0, outs)
        }
        S.Assign(pl, e) => {
            put_e(o, l, pl, 0, outs)
            put_s(o, " = ")
            put_e(o, l, e, 0, outs)
        }
        S.AssignOp(op, pl, e) => {
            put_e(o, l, pl, 0, outs)
            put_s(o, " ")
            put_s(o, bin_text(op))
            put_s(o, "= ")
            put_e(o, l, e, 0, outs)
        }
        S.Eval(e) => put_e(o, l, e, 0, outs),
        S.If(c, t, e) => {
            put_s(o, "if ")
            put_e(o, l, c, 0, outs)
            put_s(o, "\n")
            put_block(o, l, t, depth + 1, outs)
            if e.len > 0 {
                line_start(o, st.sp, depth)
                put_s(o, "else\n")
                put_block(o, l, e, depth + 1, outs)
            }
            return
        }
        S.For(v, a, z, body) => {
            put_s(o, "for ")
            put_s(o, &l.locals[v as usize].name)
            put_s(o, ": ")
            put_ty(o, l, l.locals[v as usize].ty)
            put_s(o, " in ")
            put_e(o, l, a, 0, outs)
            put_s(o, "..")
            put_e(o, l, z, 0, outs)
            put_s(o, "\n")
            put_block(o, l, body, depth + 1, outs)
            return
        }
        S.Match(e, arms) => {
            put_s(o, "match ")
            put_e(o, l, e, 0, outs)
            put_s(o, "\n")
            for i in 0..arms.len {
                let a = l.arms[(arms.first + i) as usize]
                line_start(o, a.sp, depth + 1)
                let signed = match l.types[l.exprs[e as usize].ty as usize].t {
                    T.Scalar(s) => s == Scalar.I32,
                    _ => false,
                }
                for j in 0..a.pats.len {
                    if j > 0 {
                        put_s(o, " | ")
                    }
                    put_signed(o, l.pats[(a.pats.first + j) as usize], if signed { 32 } else { 0 })
                }
                if a.default {
                    put_s(o, if a.pats.len > 0 { " | _" } else { "_" })
                }
                put_s(o, " =>\n")
                put_block(o, l, a.body, depth + 2, outs)
            }
            return
        }
        S.Return(e) => {
            put_s(o, "return")
            if e != NONE {
                put_s(o, " ")
                put_e(o, l, e, 0, outs)
            }
        }
        S.Break => put_s(o, "break"),
        S.Continue => put_s(o, "continue"),
    }
    put_s(o, "\n")
}

#[comptime]
fn bin_text(op: Bin) -> &[u8] {
    match op {
        Bin.Add => "+",
        Bin.Sub => "-",
        Bin.Mul => "*",
        Bin.Div => "/",
        Bin.Rem => "%",
        Bin.And => "&",
        Bin.Or => "|",
        Bin.Xor => "^",
        Bin.Shl => "<<",
        Bin.Shr => ">>",
        Bin.Eq => "==",
        Bin.Ne => "!=",
        Bin.Lt => "<",
        Bin.Le => "<=",
        Bin.Gt => ">",
        Bin.Ge => ">=",
        Bin.LAnd => "&&",
        Bin.LOr => "||",
    }
}

// Mote's precedence, lowest first: || && comparisons | ^ & shifts + - * / %.
#[comptime]
fn prec(op: Bin) -> u32 {
    match op {
        Bin.LOr => 1,
        Bin.LAnd => 2,
        Bin.Eq | Bin.Ne | Bin.Lt | Bin.Le | Bin.Gt | Bin.Ge => 3,
        Bin.Or => 4,
        Bin.Xor => 5,
        Bin.And => 6,
        Bin.Shl | Bin.Shr => 7,
        Bin.Add | Bin.Sub => 8,
        Bin.Mul | Bin.Div | Bin.Rem => 9,
    }
}

#[comptime]
fn put_args(o: &mut Text, l: &Lanes, r: Range, first: u16, outs: u32) {
    var j = first
    while j < r.len {
        if j > first {
            put_s(o, ", ")
        }
        put_e(o, l, l.args[(r.first + j) as usize], 0, outs)
        j += 1
    }
}

#[comptime]
fn intr_name(op: Intr) -> &[u8] {
    match op {
        Intr.Dot => "dot",
        Intr.Cross => "cross",
        Intr.Normalize => "normalize",
        Intr.Length => "length",
        Intr.Mix => "mix",
        Intr.Sin => "sin",
        Intr.Cos => "cos",
        Intr.Sqrt => "sqrt",
        Intr.Abs => "abs",
        Intr.Floor => "floor",
        Intr.Min => "min",
        Intr.Max => "max",
        Intr.Clamp => "clamp",
        Intr.Sample => "sample",
        Intr.Read => "read",
        Intr.Write => "write",
        Intr.AtomicAdd => "atomic_add",
        Intr.Barrier => "barrier",
        Intr.SubgroupSum => "subgroup_sum",
    }
}

// Expression e; parenthesised when its operator binds less than `outer`.
// outs: the varyings of the stage it is in (a Position's).
#[comptime]
pub fn put_e(o: &mut Text, l: &Lanes, e: u16, outer: u32, outs: u32) {
    let x = l.exprs[e as usize]
    match x.e {
        E.Lit(k) => {
            put_s(o, &l.lits[k as usize].text)
            match l.types[x.ty as usize].t {
                T.Scalar(s) => match s {
                    Scalar.Q(i, f) => {
                        // a q literal's raw value, as the parser rounded it
                        put_s(o, "[")
                        put_signed(o, l.lits[k as usize].bits, (i as u32) + (f as u32))
                        put_s(o, "]")
                    }
                    _ => {}
                },
                _ => {}
            }
        }
        E.Local(k) => put_s(o, &l.locals[k as usize].name),
        E.Param(k) => put_s(o, &l.params[k as usize].name),
        E.Bind(k) => put_s(o, &l.bindings[k as usize].name),
        E.Field(b, f) => {
            put_e(o, l, b, 10, outs)
            put_s(o, ".")
            put_s(o, &l.fields[f as usize].name)
        }
        E.Swizzle(b, n, sel) => {
            put_e(o, l, b, 10, outs)
            put_s(o, ".")
            for j in 0..n {
                o.push(b"xyzw"[((sel >> (2 * j)) & 3) as usize])
            }
        }
        E.Index(b, i) => {
            put_e(o, l, b, 10, outs)
            put_s(o, "[")
            put_e(o, l, i, 0, outs)
            put_s(o, "]")
        }
        E.Len(k) => {
            put_s(o, &l.bindings[k as usize].name)
            put_s(o, ".len()")
        }
        E.Unary(op, a) => {
            put_s(o, match op {
                Un.Neg => "-",
                Un.Not => "!",
                Un.Inv => "~",
            })
            put_e(o, l, a, 10, outs)
        }
        E.Binary(op, a, b) => {
            let pr = prec(op)
            if pr < outer {
                put_s(o, "(")
            }
            put_e(o, l, a, pr, outs)
            put_s(o, " ")
            put_s(o, bin_text(op))
            put_s(o, " ")
            put_e(o, l, b, pr + 1, outs)
            if pr < outer {
                put_s(o, ")")
            }
        }
        E.Convert(a) => {
            if outer > 9 {
                put_s(o, "(")
            }
            put_e(o, l, a, 10, outs)
            put_s(o, " as ")
            put_ty(o, l, x.ty)
            if outer > 9 {
                put_s(o, ")")
            }
        }
        E.Splat(a) => {
            put_s(o, "splat(")
            put_e(o, l, a, 0, outs)
            put_s(o, ")")
        }
        E.Construct(r) => {
            match l.types[x.ty as usize].t {
                T.Vec(_, _) => {
                    put_s(o, "simd(")
                    put_args(o, l, r, 0, outs)
                    put_s(o, ")")
                }
                T.Mat(_, _) => {
                    put_s(o, "mat(")
                    put_args(o, l, r, 0, outs)
                    put_s(o, ")")
                }
                T.Array(_, _) => {
                    put_s(o, "[")
                    put_args(o, l, r, 0, outs)
                    put_s(o, "]")
                }
                T.Struct(k) => {
                    let s = l.structs[k as usize]
                    put_s(o, &s.name)
                    put_s(o, " { ")
                    for j in 0..r.len {
                        if j > 0 {
                            put_s(o, ", ")
                        }
                        put_s(o, &l.fields[(s.fields.first + j) as usize].name)
                        put_s(o, ": ")
                        put_e(o, l, l.args[(r.first + j) as usize], 0, outs)
                    }
                    put_s(o, " }")
                }
                _ => {}
            }
        }
        E.Call(op, r) => {
            if op == Intr.Read || op == Intr.Write {
                put_e(o, l, l.args[r.first as usize], 10, outs)
                put_s(o, ".")
                put_s(o, intr_name(op))
                put_s(o, "(")
                put_args(o, l, r, 1, outs)
                put_s(o, ")")
            } else {
                put_s(o, intr_name(op))
                put_s(o, "(")
                put_args(o, l, r, 0, outs)
                put_s(o, ")")
            }
        }
        E.Position(r) => {
            put_s(o, "Position { clip: ")
            put_e(o, l, l.args[r.first as usize], 0, outs)
            var j: u16 = 1
            for v in 0..l.varyings.len() {
                if j >= r.len {
                    break
                }
                // the stage's varyings, in index order, follow clip
                if (outs >> (v as u32)) & 1 == 1 {
                    put_s(o, ", @")
                    put_s(o, &l.varyings[v].name)
                    put_s(o, ": ")
                    put_e(o, l, l.args[(r.first + j) as usize], 0, outs)
                    j += 1
                }
            }
            put_s(o, " }")
        }
    }
}
