// The Metal engine's interface to the compiler (docs/shader.md §11,
// docs/gpu.md §10): `lower` writes the shader's Metal Shading Language
// source (lower.mt) and the Mote source of its handle, which the compiler
// compiles with the shader's module; `dump` is what `mote check --shaders`
// prints under the lane AST. The MSL is text, compiled by the OS when the
// program loads the shader (gpu.metal's prog_load: newLibraryWithSource,
// fast math off).

use std.shader.{Header, Lanes, Stage, StageKind, BindKind, T, Scalar, msg, fail}

// What lower makes of a shader.
pub struct Image {
    pub source: [u8; ..196608],      // the handle's code (docs/gpu.md §10.3)
    pub msl: Src,                    // the shader's Metal Shading Language source
    pub msl_first: [u32; ..8],       // stage k's text: msl[msl_first[k] ..][..msl_len[k]] (mote size --shader)
    pub msl_len: [u32; ..8],
}

#[comptime]
pub fn lower(h: &Header, l: &Lanes) -> Image {
    let lo = lower_shader(h, l)
    var img = Image { source: [], msl: lo.src, msl_first: lo.first, msl_len: lo.len }
    handle_source(h, l, &img.msl, &mut img.source)
    // a capped array drops a push past its cap
    if img.source.len() == 196608 {
        fail(h.sp, &msg("engine 'msl': the shader's handle source is over 196608 bytes (docs/gpu.md §10.3)"))
    }
    img
}

// FNV-1a over the source's bytes: the checksum the dump prints and
// test/msl/fixture.sh holds to what the OS's compiler accepted.
#[comptime]
pub fn fnv(s: &[u8]) -> u32 {
    var hsh: u32 = 0x811C_9DC5
    for b in s {
        hsh = (hsh ^ (b as u32)) *% 0x0100_0193
    }
    hsh
}

#[comptime]
fn hex8(o: &mut [u8; ..65536], v: u32) {
    var k: u32 = 8
    while k > 0 {
        k -= 1
        let d = ((v >> (4 * k)) & 15) as u8
        o.push(if d < 10 { b'0' + d } else { b'a' + d - 10 })
    }
}

#[comptime]
fn put(o: &mut [u8; ..65536], s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

// A line with the source's lines, bytes and checksum, then the source,
// indented four spaces.
#[comptime]
pub fn dump(h: &Header, l: &Lanes, img: &Image, out: &mut [u8; ..65536]) {
    let _ = h
    let _ = l
    var lines: u64 = 0
    for c in img.msl {
        if c == b'\n' {
            lines += 1
        }
    }
    put(out, "  msl: ")
    put(out, &dnum(lines))
    put(out, " lines, ")
    put(out, &dnum(img.msl.len() as u64))
    put(out, " bytes, fnv1a ")
    hex8(out, fnv(&img.msl))
    out.push(b'\n')
    var bol = true
    for ch in img.msl {
        if bol && ch != b'\n' {
            put(out, "    ")
        }
        out.push(ch)
        bol = ch == b'\n'
    }
}

// ---- the handle's source (docs/gpu.md §10.3) --------------------------------------------

#[comptime]
fn src(o: &mut [u8; ..196608], s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

#[comptime]
fn srcn(o: &mut [u8; ..196608], v: u64) {
    for c in dnum(v) {
        o.push(c)
    }
}

// S__NAME: a generated item of shader S.
#[comptime]
fn item(o: &mut [u8; ..196608], h: &Header, n: &[u8]) {
    src(o, &h.name)
    src(o, "__")
    src(o, n)
}

#[comptime]
fn kind_of(k: BindKind) -> u8 {
    match k {
        BindKind.Uniform => 1,
        BindKind.Storage => 2,
        BindKind.Texture => 3,
        BindKind.Sampler => 4,
        BindKind.Push => 6,
    }
}

// The text as a Mote string literal's body: \n, \" and \\ escaped.
#[comptime]
fn escaped(o: &mut [u8; ..196608], s: &[u8]) {
    for ch in s {
        if ch == b'\n' {
            src(o, "\\n")
        } else if ch == b'"' {
            src(o, "\\\"")
        } else if ch == b'\\' {
            src(o, "\\\\")
        } else {
            let _ = o.push(ch)
        }
    }
}

#[comptime]
fn handle_source(h: &Header, l: &Lanes, msl: &Src, o: &mut [u8; ..196608]) {
    src(o, "// hal.engines.msl: shader ")
    src(o, &h.name)
    src(o, " (docs/gpu.md §10.3), as its lower wrote it\n")
    src(o, "use hal.host as ")
    item(o, h, "host\n")
    src(o, "use gpu as ")
    item(o, h, "gpu\n")
    src(o, "use gpu.metal as ")
    item(o, h, "mtl\n\n")
    // the source, zero-terminated for NSString
    src(o, "static ")
    item(o, h, "MSL: [u8; ")
    srcn(o, msl.len() as u64 + 1)
    src(o, "] = \"")
    escaped(o, msl)
    src(o, "\\0\"\n")
    // each stage's entry name, zero-terminated, one after another
    var names: u64 = 0
    for st in l.stages {
        names += 6 + st.name.len() as u64
    }
    src(o, "static ")
    item(o, h, "NAMES: [u8; ")
    srcn(o, names)
    src(o, "] = \"")
    for st in l.stages {
        src(o, "mote_")
        src(o, &st.name)
        src(o, "\\0")
    }
    src(o, "\"\n")
    src(o, "const ")
    item(o, h, "STAGES: [")
    item(o, h, "mtl.Stage; ")
    srcn(o, l.stages.len() as u64)
    src(o, "] = [\n")
    var at: u64 = 0
    for k in 0..l.stages.len() {
        let st = l.stages[k]
        src(o, "    ")
        item(o, h, "mtl.Stage { kind: ")
        srcn(o, match st.kind {
            StageKind.Compute => 1,
            StageKind.Vertex => 2,
            StageKind.Fragment => 3,
        })
        src(o, ", name: ")
        srcn(o, at)
        src(o, ", workgroup: ")
        srcn(o, st.workgroup as u64)
        src(o, " },\n")
        at += 6 + st.name.len() as u64
    }
    src(o, "]\n")
    // the bindings by slot, push apart
    var push: u32 = 0
    var nb: u32 = 0
    for b in l.bindings {
        if b.kind == BindKind.Push {
            push = l.types[b.ty as usize].size
        } else {
            nb += 1
        }
    }
    src(o, "const ")
    item(o, h, "KINDS: [u8; ")
    srcn(o, nb as u64)
    src(o, "] = [")
    var first = true
    for slot in 0..nb {
        for b in l.bindings {
            if b.kind != BindKind.Push && b.slot as u32 == slot {
                if !first {
                    src(o, ", ")
                }
                first = false
                srcn(o, kind_of(b.kind) as u64)
            }
        }
    }
    src(o, "]\n")
    // a draw's topology: MTLPrimitiveType
    let tops: [u32; 5] = [0, 1, 2, 3, 4]
    for t in 0..5 {
        src(o, "const ")
        item(o, h, if t == 0 { "TOP_PointList" } else if t == 1 { "TOP_LineList" } else if t == 2 { "TOP_LineStrip" } else if t == 3 { "TOP_TriangleList" } else { "TOP_TriangleStrip" })
        src(o, ": u32 = ")
        srcn(o, tops[t] as u64)
        src(o, "\n")
    }
    src(o, "const ")
    item(o, h, "INSTANCES: u32 = 1\n")
    src(o, "const ")
    item(o, h, "VERTICES: u32 = 3\n\n")
    // the handle
    src(o, "pub struct ")
    item(o, h, "Lanes {\n    dev: &mut ")
    item(o, h, "gpu.Gpu,\n    prog: ")
    item(o, h, "mtl.Prog,\n}\n\n")
    src(o, "fn ")
    item(o, h, "load(dev: &mut ")
    item(o, h, "gpu.Gpu) -> ")
    item(o, h, "Lanes {\n    let p = ")
    item(o, h, "mtl.prog_load(")
    item(o, h, "gpu.device(dev), &")
    item(o, h, "MSL, &")
    item(o, h, "NAMES, &")
    item(o, h, "STAGES, &")
    item(o, h, "KINDS, ")
    srcn(o, push as u64)
    src(o, ").unwrap()\n")
    for k in 0..l.stages.len() {
        src(o, "    ")
        item(o, h, "gpu.name_stage(")
        item(o, h, "mtl.stage_mark(&p, ")
        srcn(o, k as u64)
        src(o, "), \"")
        src(o, &h.name)
        src(o, ".")
        src(o, &l.stages[k].name)
        src(o, "\")\n")
    }
    src(o, "    ")
    item(o, h, "Lanes { dev: dev, prog: p }\n}\n\n")
    for b in l.bindings {
        src(o, "fn ")
        item(o, h, "bind_")
        src(o, &b.name)
        src(o, "(h: &mut ")
        item(o, h, "Lanes, v: &")
        match b.kind {
            BindKind.Uniform => {
                struct_name(o, l, b.ty)
                src(o, ") { ")
                item(o, h, "mtl.bind_uniform(")
                item(o, h, "gpu.device(h.dev), &mut h.prog, ")
                srcn(o, b.slot as u64)
                src(o, ", ")
                item(o, h, "host.addr_of(v), ")
                srcn(o, l.types[b.ty as usize].size as u64)
                src(o, ") }\n")
            }
            BindKind.Push => {
                struct_name(o, l, b.ty)
                src(o, ") { ")
                item(o, h, "mtl.bind_push(&mut h.prog, ")
                item(o, h, "host.addr_of(v), ")
                srcn(o, l.types[b.ty as usize].size as u64)
                src(o, ") }\n")
            }
            BindKind.Storage => {
                if b.writable {
                    src(o, "mut ")
                }
                item(o, h, "gpu.Buffer<")
                if let T.Array(e, _) = l.types[b.ty as usize].t {
                    elem_name(o, l, e)
                }
                src(o, ">) { ")
                item(o, h, "mtl.bind_storage(&mut h.prog, ")
                srcn(o, b.slot as u64)
                src(o, ", ")
                item(o, h, "gpu.raw(v)) }\n")
            }
            BindKind.Texture => {
                item(o, h, "gpu.Texture) { ")
                item(o, h, "mtl.bind_texture(&mut h.prog, ")
                srcn(o, b.slot as u64)
                src(o, ", ")
                item(o, h, "gpu.raw_texture(v)) }\n")
            }
            BindKind.Sampler => {
                item(o, h, "gpu.Sampler) { ")
                item(o, h, "mtl.bind_sampler(&mut h.prog, ")
                srcn(o, b.slot as u64)
                src(o, ", ")
                item(o, h, "gpu.raw_sampler(v)) }\n")
            }
        }
    }
    for k in 0..l.stages.len() {
        let st = l.stages[k]
        if st.kind == StageKind.Compute {
            src(o, "fn ")
            item(o, h, "run_")
            src(o, &st.name)
            src(o, "(h: &mut ")
            item(o, h, "Lanes, groups: u32) { ")
            item(o, h, "mtl.dispatch(")
            item(o, h, "gpu.device(h.dev), &mut h.prog, ")
            srcn(o, k as u64)
            src(o, ", groups, 1, 1) }\n")
        }
    }
    for v in 0..l.stages.len() {
        for f in 0..l.stages.len() {
            if l.stages[v].kind == StageKind.Vertex && l.stages[f].kind == StageKind.Fragment {
                src(o, "fn ")
                item(o, h, "draw_")
                src(o, &l.stages[v].name)
                src(o, "_")
                src(o, &l.stages[f].name)
                src(o, "(h: &mut ")
                item(o, h, "Lanes, instances: u32, vertices: u32, topology: u32, blend: bool, depth: bool) {\n    ")
                item(o, h, "mtl.draw(")
                item(o, h, "gpu.device(h.dev), &mut h.prog, ")
                srcn(o, v as u64)
                src(o, ", ")
                srcn(o, f as u64)
                src(o, ", instances, vertices, topology, if blend { 1 } else { 0 }, if depth { 1 } else { 0 })\n}\n")
            }
        }
    }
    src(o, "fn ")
    item(o, h, "submit(h: &mut ")
    item(o, h, "Lanes) { ")
    item(o, h, "gpu.flush(h.dev) }\n")
    src(o, "async fn ")
    item(o, h, "readback(h: &mut ")
    item(o, h, "Lanes) { await ")
    item(o, h, "gpu.submit(h.dev) }\n")
}

#[comptime]
fn struct_name(o: &mut [u8; ..196608], l: &Lanes, ty: u16) {
    if let T.Struct(s) = l.types[ty as usize].t {
        src(o, &l.structs[s as usize].name)
    }
}

// A storage buffer's element type as Mote writes it.
#[comptime]
fn elem_name(o: &mut [u8; ..196608], l: &Lanes, e: u16) {
    match l.types[e as usize].t {
        T.Struct(s) => src(o, &l.structs[s as usize].name),
        T.Scalar(s) => src(o, &scalar_mote(s)),
        T.Vec(s, n) => {
            // a buffer of vectors: simd<T, N>, as std.gpu's Buffer holds it
            src(o, "simd<")
            src(o, &scalar_mote(s))
            src(o, ", ")
            srcn(o, n as u64)
            src(o, ">")
        }
        _ => src(o, "u32"),
    }
}

#[comptime]
fn scalar_mote(s: Scalar) -> [u8; ..8] {
    var r: [u8; ..8] = []
    let t = match s {
        Scalar.Bool => "bool",
        Scalar.I32 => "i32",
        Scalar.U32 => "u32",
        Scalar.F32 => "f32",
        _ => "u32",
    }
    for c in t {
        r.push(c)
    }
    r
}
