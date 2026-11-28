// The SPIR-V disassembler: a module's words as `spirv-dis --raw-id`
// writes them (docs/gpu.md §3.5), for every opcode and operand kind the
// engine emits. It is the engine's dump (`mote check --shaders`), and
// test/spirv/ compares it with spirv-dis's own text of the same binary.
// Everything is #[comptime].

pub type Text = [u8; ..262144]

// ---- text ----------------------------------------------------------------------

#[comptime]
fn dout(o: &mut Text, s: &[u8]) {
    for c in s {
        o.push(c)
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
fn ddec(o: &mut Text, v: u64) {
    dout(o, &dnum(v))
}

#[comptime]
fn dsdec(o: &mut Text, v: u32) {
    if v & 0x8000_0000 != 0 {
        o.push(b'-')
        ddec(o, ((v ^ 0xFFFF_FFFF) + 1) as u64)
    } else {
        ddec(o, v as u64)
    }
}

#[comptime]
fn did(o: &mut Text, v: u32) {
    o.push(b'%')
    ddec(o, v as u64)
}

// ---- f32 as printf's %.9g, the way spirv-dis prints a float constant --------------

// A number as base-10^9 limbs, least significant first.
struct Big {
    l: [u32; ..64],
}

#[comptime]
fn big_mul(b: &mut Big, k: u32) {
    var carry: u64 = 0
    for i in 0..b.l.len() {
        let t = b.l[i] as u64 * k as u64 + carry
        b.l[i] = (t % 1_000_000_000) as u32
        carry = t / 1_000_000_000
    }
    while carry > 0 {
        b.l.push((carry % 1_000_000_000) as u32)
        carry = carry / 1_000_000_000
    }
}

// The decimal digits of b, most significant first.
#[comptime]
fn big_digits(b: &Big) -> [u8; ..600] {
    var r: [u8; ..600] = []
    var i = b.l.len()
    var first = true
    while i > 0 {
        i -= 1
        let d = dnum(b.l[i] as u64)
        if !first {
            for _ in d.len()..9 {
                r.push(b'0')
            }
        }
        out_digits(&mut r, &d)
        first = false
    }
    r
}

#[comptime]
fn out_digits(r: &mut [u8; ..600], d: &[u8]) {
    for c in d {
        r.push(c)
    }
}

// The bits of an f32 as %.9g writes the value: the nine significant digits
// of the exact value rounded half to even, trailing zeros removed, fixed
// notation for a decimal exponent from -4 to 8, else d.ddde±XX.
#[comptime]
pub fn put_f32(o: &mut Text, bits: u32) {
    let neg = bits & 0x8000_0000 != 0
    let ex = ((bits >> 23) & 0xFF) as i32
    let frac = bits & 0x7F_FFFF
    if neg {
        o.push(b'-')
    }
    if ex == 255 {
        // spirv-dis writes these as hex floats
        if frac == 0 {
            dout(o, "0x1p+128")
        } else {
            dout(o, "0x1.")
            ddec(o, frac as u64)
            dout(o, "p+128")
        }
        return
    }
    if ex == 0 && frac == 0 {
        o.push(b'0')
        return
    }
    var m: u64 = frac as u64
    var e: i32 = ex - 150
    if ex == 0 {
        e = -149
    } else {
        m = m | 0x80_0000
    }
    // the value is m * 2^e = S * 10^shift, S an integer
    var b = Big { l: [] }
    b.l.push((m % 1_000_000_000) as u32)
    if m >= 1_000_000_000 {
        b.l.push((m / 1_000_000_000) as u32)
    }
    var shift: i32 = 0
    if e >= 0 {
        for _ in 0..e {
            big_mul(&mut b, 2)
        }
    } else {
        for _ in 0..(0 - e) {
            big_mul(&mut b, 5)
        }
        shift = e
    }
    let s = big_digits(&b)
    let n = s.len() as i32
    var x: i32 = n - 1 + shift   // the decimal exponent of the first digit
    // round to 9 significant digits, half to even
    var d: [u8; ..10] = []
    for i in 0..9 {
        d.push(if i < s.len() { s[i] } else { b'0' })
    }
    if s.len() > 9 {
        let first = s[9]
        var rest_zero = true
        for i in 10..s.len() {
            if s[i] != b'0' {
                rest_zero = false
            }
        }
        let up = first > b'5' || (first == b'5' && (!rest_zero || (d[8] - b'0') % 2 == 1))
        if up {
            var k: usize = 9
            var carry = true
            while carry && k > 0 {
                k -= 1
                if d[k] == b'9' {
                    d[k] = b'0'
                } else {
                    d[k] += 1
                    carry = false
                }
            }
            if carry {
                // 999999999 rounded up: 1 and a higher exponent
                d[0] = b'1'
                x += 1
            }
        }
    }
    var len: usize = 9
    while len > 1 && d[len - 1] == b'0' {
        len -= 1
    }
    if x < -4 || x >= 9 {
        o.push(d[0])
        if len > 1 {
            o.push(b'.')
            for i in 1..len {
                o.push(d[i])
            }
        }
        o.push(b'e')
        if x < 0 {
            o.push(b'-')
        } else {
            o.push(b'+')
        }
        let ax = if x < 0 { 0 - x } else { x }
        if ax < 10 {
            o.push(b'0')
        }
        ddec(o, ax as u64)
    } else if x < 0 {
        dout(o, "0.")
        for _ in 0..(0 - x - 1) {
            o.push(b'0')
        }
        for i in 0..len {
            o.push(d[i])
        }
    } else {
        let whole = (x + 1) as usize
        for i in 0..whole {
            o.push(if i < len { d[i] } else { b'0' })
        }
        if len > whole {
            o.push(b'.')
            for i in whole..len {
                o.push(d[i])
            }
        }
    }
}

// ---- enumerants ----------------------------------------------------------------

#[comptime]
fn enum_name(o: &mut Text, kind: u8, v: u32) {
    let s: &[u8] = match kind {
        K_CAP => match v {
            0 => "Matrix",
            1 => "Shader",
            9 => "Float16",
            10 => "Float64",
            11 => "Int64",
            22 => "Int16",
            56 => "StorageImageWriteWithoutFormat",
            61 => "GroupNonUniform",
            63 => "GroupNonUniformArithmetic",
            _ => "",
        },
        K_ADDR => match v {
            0 => "Logical",
            _ => "",
        },
        K_MEM => match v {
            1 => "GLSL450",
            3 => "Vulkan",
            _ => "",
        },
        K_MODEL => match v {
            0 => "Vertex",
            4 => "Fragment",
            5 => "GLCompute",
            _ => "",
        },
        K_SC => match v {
            0 => "UniformConstant",
            1 => "Input",
            2 => "Uniform",
            3 => "Output",
            4 => "Workgroup",
            6 => "Private",
            7 => "Function",
            9 => "PushConstant",
            12 => "StorageBuffer",
            _ => "",
        },
        K_DIM => match v {
            0 => "1D",
            1 => "2D",
            2 => "3D",
            3 => "Cube",
            _ => "",
        },
        K_FORMAT => match v {
            0 => "Unknown",
            1 => "Rgba32f",
            2 => "Rgba16f",
            3 => "R32f",
            4 => "Rgba8",
            _ => "",
        },
        K_BUILTIN => match v {
            0 => "Position",
            1 => "PointSize",
            15 => "FragCoord",
            16 => "PointCoord",
            17 => "FrontFacing",
            22 => "FragDepth",
            24 => "NumWorkgroups",
            25 => "WorkgroupSize",
            26 => "WorkgroupId",
            27 => "LocalInvocationId",
            28 => "GlobalInvocationId",
            29 => "LocalInvocationIndex",
            36 => "SubgroupSize",
            41 => "SubgroupLocalInvocationId",
            42 => "VertexIndex",
            43 => "InstanceIndex",
            _ => "",
        },
        K_GLSL => match v {
            1 => "Round",
            3 => "Trunc",
            4 => "FAbs",
            5 => "SAbs",
            6 => "FSign",
            8 => "Floor",
            9 => "Ceil",
            10 => "Fract",
            13 => "Sin",
            14 => "Cos",
            15 => "Tan",
            25 => "Atan2",
            26 => "Pow",
            27 => "Exp",
            28 => "Log",
            31 => "Sqrt",
            32 => "InverseSqrt",
            37 => "FMin",
            38 => "UMin",
            39 => "SMin",
            40 => "FMax",
            41 => "UMax",
            42 => "SMax",
            43 => "FClamp",
            44 => "UClamp",
            45 => "SClamp",
            46 => "FMix",
            48 => "Step",
            49 => "SmoothStep",
            50 => "Fma",
            66 => "Length",
            67 => "Distance",
            68 => "Cross",
            69 => "Normalize",
            71 => "Reflect",
            81 => "NClamp",
            _ => "",
        },
        K_GROUPOP => match v {
            0 => "Reduce",
            1 => "InclusiveScan",
            2 => "ExclusiveScan",
            _ => "",
        },
        _ => "",
    }
    if s.len() > 0 {
        dout(o, s)
    } else {
        ddec(o, v as u64)
    }
}

const K_CAP: u8 = 1
const K_ADDR: u8 = 2
const K_MEM: u8 = 3
const K_MODEL: u8 = 4
const K_SC: u8 = 5
const K_DIM: u8 = 6
const K_FORMAT: u8 = 7
const K_BUILTIN: u8 = 8
const K_GLSL: u8 = 9
const K_GROUPOP: u8 = 10

// A decoration and its literal operands, from word i; the words used.
#[comptime]
fn decoration(o: &mut Text, w: &[u32], i: usize, end: usize) {
    let d = w[i]
    let s: &[u8] = match d {
        2 => "Block",
        5 => "ColMajor",
        6 => "ArrayStride",
        7 => "MatrixStride",
        11 => "BuiltIn",
        14 => "Flat",
        13 => "NoPerspective",
        24 => "NonWritable",
        25 => "NonReadable",
        23 => "Coherent",
        19 => "Restrict",
        30 => "Location",
        33 => "Binding",
        34 => "DescriptorSet",
        35 => "Offset",
        42 => "NoContraction",
        _ => "",
    }
    if s.len() > 0 {
        dout(o, s)
    } else {
        ddec(o, d as u64)
    }
    var k = i + 1
    while k < end {
        o.push(b' ')
        if d == DECO_BUILTIN {
            enum_name(o, K_BUILTIN, w[k])
        } else {
            ddec(o, w[k] as u64)
        }
        k += 1
    }
}

// ---- the instructions ----------------------------------------------------------------

// How an opcode reads: its name, whether it has a result type and a result,
// and the kinds of its remaining operands, one letter each:
//   i  an id            I  ids to the end
//   n  a literal        N  literals to the end
//   s  a string         c  a constant's value, by its result type
//   e  an enumerant of the kind in the next letter (C cap, A addressing,
//      M memory model, X execution model, S storage class, D dim, F format,
//      G group operation)
//   m  an execution mode and its literals   d  a decoration and its literals
//   f  function control  l  selection control  L  loop control
//   x  an extended instruction (GLSL.std.450)  w  OpSwitch's literal/label pairs
struct Shape {
    name: [u8; ..40],
    typed: bool,
    result: bool,
    ops: [u8; ..12],
}

#[comptime]
fn sh(name: &[u8], typed: bool, result: bool, ops: &[u8]) -> Shape {
    var s = Shape { name: [], typed: typed, result: result, ops: [] }
    for c in name {
        s.name.push(c)
    }
    for c in ops {
        s.ops.push(c)
    }
    s
}

// An opcode of the binary arithmetic and comparison family: typed, a
// result, two ids.
#[comptime]
fn bin(name: &[u8]) -> Shape { sh(name, true, true, "ii") }

#[comptime]
fn shape(op: u32) -> Shape {
    match op {
        0 => sh("OpNop", false, false, ""),
        1 => sh("OpUndef", true, true, ""),
        5 => sh("OpName", false, false, "is"),
        6 => sh("OpMemberName", false, false, "ins"),
        10 => sh("OpExtension", false, false, "s"),
        11 => sh("OpExtInstImport", false, true, "s"),
        12 => sh("OpExtInst", true, true, "ixI"),
        14 => sh("OpMemoryModel", false, false, "eAeM"),
        15 => sh("OpEntryPoint", false, false, "eXisI"),
        16 => sh("OpExecutionMode", false, false, "im"),
        17 => sh("OpCapability", false, false, "eC"),
        19 => sh("OpTypeVoid", false, true, ""),
        20 => sh("OpTypeBool", false, true, ""),
        21 => sh("OpTypeInt", false, true, "nn"),
        22 => sh("OpTypeFloat", false, true, "n"),
        23 => sh("OpTypeVector", false, true, "in"),
        24 => sh("OpTypeMatrix", false, true, "in"),
        25 => sh("OpTypeImage", false, true, "ieDnnnneF"),
        26 => sh("OpTypeSampler", false, true, ""),
        27 => sh("OpTypeSampledImage", false, true, "i"),
        28 => sh("OpTypeArray", false, true, "ii"),
        29 => sh("OpTypeRuntimeArray", false, true, "i"),
        30 => sh("OpTypeStruct", false, true, "I"),
        32 => sh("OpTypePointer", false, true, "eSi"),
        33 => sh("OpTypeFunction", false, true, "iI"),
        41 => sh("OpConstantTrue", true, true, ""),
        42 => sh("OpConstantFalse", true, true, ""),
        43 => sh("OpConstant", true, true, "c"),
        44 => sh("OpConstantComposite", true, true, "I"),
        46 => sh("OpConstantNull", true, true, ""),
        54 => sh("OpFunction", true, true, "fi"),
        55 => sh("OpFunctionParameter", true, true, ""),
        56 => sh("OpFunctionEnd", false, false, ""),
        57 => sh("OpFunctionCall", true, true, "iI"),
        59 => sh("OpVariable", true, true, "eSI"),
        61 => sh("OpLoad", true, true, "i"),
        62 => sh("OpStore", false, false, "ii"),
        65 => sh("OpAccessChain", true, true, "iI"),
        68 => sh("OpArrayLength", true, true, "in"),
        71 => sh("OpDecorate", false, false, "id"),
        72 => sh("OpMemberDecorate", false, false, "ind"),
        77 => sh("OpVectorExtractDynamic", true, true, "ii"),
        78 => sh("OpVectorInsertDynamic", true, true, "iii"),
        79 => sh("OpVectorShuffle", true, true, "iiN"),
        80 => sh("OpCompositeConstruct", true, true, "I"),
        81 => sh("OpCompositeExtract", true, true, "iN"),
        82 => sh("OpCompositeInsert", true, true, "iiN"),
        83 => sh("OpCopyObject", true, true, "i"),
        84 => sh("OpTranspose", true, true, "i"),
        86 => sh("OpSampledImage", true, true, "ii"),
        87 => sh("OpImageSampleImplicitLod", true, true, "iio"),
        88 => sh("OpImageSampleExplicitLod", true, true, "iio"),
        95 => sh("OpImageFetch", true, true, "iio"),
        98 => sh("OpImageRead", true, true, "iio"),
        99 => sh("OpImageWrite", false, false, "iiio"),
        109 => sh("OpConvertFToU", true, true, "i"),
        110 => sh("OpConvertFToS", true, true, "i"),
        111 => sh("OpConvertSToF", true, true, "i"),
        112 => sh("OpConvertUToF", true, true, "i"),
        113 => sh("OpUConvert", true, true, "i"),
        114 => sh("OpSConvert", true, true, "i"),
        115 => sh("OpFConvert", true, true, "i"),
        124 => sh("OpBitcast", true, true, "i"),
        126 => sh("OpSNegate", true, true, "i"),
        127 => sh("OpFNegate", true, true, "i"),
        128 => bin("OpIAdd"),
        129 => bin("OpFAdd"),
        130 => bin("OpISub"),
        131 => bin("OpFSub"),
        132 => bin("OpIMul"),
        133 => bin("OpFMul"),
        134 => bin("OpUDiv"),
        135 => bin("OpSDiv"),
        136 => bin("OpFDiv"),
        137 => bin("OpUMod"),
        138 => bin("OpSRem"),
        139 => bin("OpSMod"),
        140 => bin("OpFRem"),
        141 => bin("OpFMod"),
        142 => bin("OpVectorTimesScalar"),
        143 => bin("OpMatrixTimesScalar"),
        144 => bin("OpVectorTimesMatrix"),
        145 => bin("OpMatrixTimesVector"),
        146 => bin("OpMatrixTimesMatrix"),
        148 => bin("OpDot"),
        154 => sh("OpAny", true, true, "i"),
        155 => sh("OpAll", true, true, "i"),
        156 => sh("OpIsNan", true, true, "i"),
        164 => bin("OpLogicalEqual"),
        165 => bin("OpLogicalNotEqual"),
        166 => bin("OpLogicalOr"),
        167 => bin("OpLogicalAnd"),
        168 => sh("OpLogicalNot", true, true, "i"),
        169 => sh("OpSelect", true, true, "iii"),
        170 => bin("OpIEqual"),
        171 => bin("OpINotEqual"),
        172 => bin("OpUGreaterThan"),
        173 => bin("OpSGreaterThan"),
        174 => bin("OpUGreaterThanEqual"),
        175 => bin("OpSGreaterThanEqual"),
        176 => bin("OpULessThan"),
        177 => bin("OpSLessThan"),
        178 => bin("OpULessThanEqual"),
        179 => bin("OpSLessThanEqual"),
        180 => bin("OpFOrdEqual"),
        182 => bin("OpFOrdNotEqual"),
        183 => bin("OpFUnordNotEqual"),
        184 => bin("OpFOrdLessThan"),
        186 => bin("OpFOrdGreaterThan"),
        188 => bin("OpFOrdLessThanEqual"),
        190 => bin("OpFOrdGreaterThanEqual"),
        194 => bin("OpShiftRightLogical"),
        195 => bin("OpShiftRightArithmetic"),
        196 => bin("OpShiftLeftLogical"),
        197 => bin("OpBitwiseOr"),
        198 => bin("OpBitwiseXor"),
        199 => bin("OpBitwiseAnd"),
        200 => sh("OpNot", true, true, "i"),
        224 => sh("OpControlBarrier", false, false, "iii"),
        225 => sh("OpMemoryBarrier", false, false, "ii"),
        234 => sh("OpAtomicIAdd", true, true, "iiii"),
        245 => sh("OpPhi", true, true, "I"),
        246 => sh("OpLoopMerge", false, false, "iiL"),
        247 => sh("OpSelectionMerge", false, false, "il"),
        248 => sh("OpLabel", false, true, ""),
        249 => sh("OpBranch", false, false, "i"),
        250 => sh("OpBranchConditional", false, false, "iiiN"),
        251 => sh("OpSwitch", false, false, "iiw"),
        252 => sh("OpKill", false, false, ""),
        253 => sh("OpReturn", false, false, ""),
        254 => sh("OpReturnValue", false, false, "i"),
        255 => sh("OpUnreachable", false, false, ""),
        349 => sh("OpGroupNonUniformIAdd", true, true, "ieGi"),
        350 => sh("OpGroupNonUniformFAdd", true, true, "ieGi"),
        _ => sh("", false, false, "N"),
    }
}

// What an id is, for printing a constant: 1 an integer, 2 a float; its
// width; its signedness.
struct Ty {
    kind: u8,
    width: u8,
    signed: bool,
}

// The module's text (spirv-dis --raw-id).
#[comptime]
pub fn dis(w: &[u32], o: &mut Text) {
    dout(o, "; SPIR-V\n; Version: ")
    ddec(o, ((w[1] >> 16) & 0xFF) as u64)
    o.push(b'.')
    ddec(o, ((w[1] >> 8) & 0xFF) as u64)
    dout(o, "\n; Generator: Khronos; ")
    ddec(o, (w[2] & 0xFFFF) as u64)
    dout(o, "\n; Bound: ")
    ddec(o, w[3] as u64)
    dout(o, "\n; Schema: 0\n")
    var types: [Ty; ..8192] = []
    var vty: [u32; ..8192] = []   // each value's type (an OpSwitch's literals are its selector's)
    for _ in 0..w[3] {
        types.push(Ty { kind: 0, width: 0, signed: false })
        vty.push(0)
    }
    var i: usize = 5
    while i < w.len() {
        let op = w[i] & 0xFFFF
        let n = (w[i] >> 16) as usize
        let end = i + n
        let s = shape(op)
        var k = i + 1
        var rtype: u32 = 0
        if s.typed {
            rtype = w[k]
            k += 1
        }
        if s.result {
            let r = w[k]
            k += 1
            if s.typed && (r as usize) < vty.len() {
                vty[r as usize] = rtype
            }
            var txt: [u8; ..20] = []
            txt.push(b'%')
            for c in dnum(r as u64) {
                txt.push(c)
            }
            for _ in txt.len()..12 {
                o.push(b' ')
            }
            dout(o, &txt)
            dout(o, " = ")
            if op == OP_TYPE_INT && (r as usize) < types.len() {
                types[r as usize] = Ty { kind: 1, width: w[k] as u8, signed: w[k + 1] != 0 }
            } else if op == OP_TYPE_FLOAT && (r as usize) < types.len() {
                types[r as usize] = Ty { kind: 2, width: w[k] as u8, signed: true }
            }
        } else {
            dout(o, "               ")
        }
        if s.name.len() > 0 {
            dout(o, &s.name)
        } else {
            dout(o, "Op")
            ddec(o, op as u64)
        }
        if s.typed {
            o.push(b' ')
            did(o, rtype)
        }
        var j: usize = 0
        while j < s.ops.len() && k < end {
            let c = s.ops[j]
            j += 1
            if c == b'i' {
                o.push(b' ')
                did(o, w[k])
                k += 1
            } else if c == b'I' {
                while k < end {
                    o.push(b' ')
                    did(o, w[k])
                    k += 1
                }
            } else if c == b'n' {
                o.push(b' ')
                ddec(o, w[k] as u64)
                k += 1
            } else if c == b'N' {
                while k < end {
                    o.push(b' ')
                    ddec(o, w[k] as u64)
                    k += 1
                }
            } else if c == b's' {
                dout(o, " \"")
                var done = false
                while !done && k < end {
                    let x = w[k]
                    k += 1
                    for b in 0..4 {
                        let ch = ((x >> (8 * b)) & 0xFF) as u8
                        if ch == 0 {
                            done = true
                        }
                        if !done {
                            if ch == b'"' || ch == b'\\' {
                                o.push(b'\\')
                            }
                            o.push(ch)
                        }
                    }
                }
                let _ = o.push(b'"')
            } else if c == b'c' {
                o.push(b' ')
                let t = if (rtype as usize) < types.len() { types[rtype as usize] } else { Ty { kind: 0, width: 0, signed: false } }
                if t.kind == 2 && t.width == 32 {
                    put_f32(o, w[k])
                } else if t.kind == 1 && t.width == 32 && t.signed {
                    dsdec(o, w[k])
                } else if t.width == 64 && k + 1 < end {
                    ddec(o, (w[k + 1] as u64) << 32 | w[k] as u64)
                    k += 1
                } else {
                    ddec(o, w[k] as u64)
                }
                k += 1
            } else if c == b'e' {
                let kc = s.ops[j]
                j += 1
                let kind: u8 = if kc == b'C' { K_CAP } else if kc == b'A' { K_ADDR } else if kc == b'M' { K_MEM } else if kc == b'X' { K_MODEL } else if kc == b'S' { K_SC } else if kc == b'D' { K_DIM } else if kc == b'F' { K_FORMAT } else { K_GROUPOP }
                o.push(b' ')
                enum_name(o, kind, w[k])
                k += 1
            } else if c == b'm' {
                o.push(b' ')
                let mode = w[k]
                k += 1
                if mode == MODE_LOCAL_SIZE {
                    dout(o, "LocalSize")
                } else if mode == MODE_ORIGIN_UPPER_LEFT {
                    dout(o, "OriginUpperLeft")
                } else {
                    ddec(o, mode as u64)
                }
                while k < end {
                    o.push(b' ')
                    ddec(o, w[k] as u64)
                    k += 1
                }
            } else if c == b'd' {
                o.push(b' ')
                decoration(o, w, k, end)
                k = end
            } else if c == b'f' || c == b'l' || c == b'L' {
                o.push(b' ')
                let v = w[k]
                k += 1
                if v == 0 {
                    dout(o, "None")
                } else if c == b'L' && v == 1 {
                    dout(o, "Unroll")
                } else if c == b'L' && v == 2 {
                    dout(o, "DontUnroll")
                } else {
                    ddec(o, v as u64)
                }
            } else if c == b'o' {
                // image operands: the mask by name, then its ids
                o.push(b' ')
                let mask = w[k]
                k += 1
                var first = true
                let names: [u32; 4] = [1, 2, 4, 8]
                for bit in names {
                    if mask & bit != 0 {
                        if !first {
                            o.push(b'|')
                        }
                        first = false
                        dout(o, if bit == 1 { "Bias" } else if bit == 2 { "Lod" } else if bit == 4 { "Grad" } else { "ConstOffset" })
                    }
                }
                if first {
                    dout(o, "None")
                }
                while k < end {
                    o.push(b' ')
                    did(o, w[k])
                    k += 1
                }
            } else if c == b'x' {
                o.push(b' ')
                enum_name(o, K_GLSL, w[k])
                k += 1
            } else if c == b'w' {
                let st = vty[w[i + 1] as usize]
                let signed = (st as usize) < types.len() && types[st as usize].signed && types[st as usize].kind == 1
                while k + 1 < end {
                    o.push(b' ')
                    if signed {
                        dsdec(o, w[k])
                    } else {
                        ddec(o, w[k] as u64)
                    }
                    o.push(b' ')
                    did(o, w[k + 1])
                    k += 2
                }
            }
        }
        o.push(b'\n')
        i = if n == 0 { w.len() } else { end }
    }
}
