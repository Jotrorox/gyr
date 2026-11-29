// hal.engines.spirv: the Vulkan engine of the shader construct
// (docs/gpu.md). A stage of a shader becomes a SPIR-V module at compile
// time, emitted directly as binary words: no glslang, no driver. This file
// is the module writer every lowering uses (docs/gpu.md §3): the binary's
// logical layout (SPIR-V 1.3, §2.4: capabilities, extensions, imports, the
// memory model, entry points, execution modes, debug names, annotations,
// types and constants and global variables, functions), each section a
// list of words that a function appends to, put together by `words`. Ids
// are numbered from 1 in the order they are asked for; a type is made once
// (§2.8 of the specification forbids two non-aggregate types with the same
// operands), a constant too. Everything here is #[comptime].

pub const MAGIC: u32 = 0x0723_0203
pub const VERSION: u32 = 0x0001_0300        // SPIR-V 1.3: Vulkan 1.1 and later
pub const GENERATOR: u32 = 0                // no registered tool id

// What a section holds; the module's words at most.
pub const MAX_WORDS: usize = 32768
pub type Words = [u32; ..32768]

// ---- opcodes (SPIR-V 1.3, §3.32) ---------------------------------------------

pub const OP_NOP: u32 = 0
pub const OP_UNDEF: u32 = 1
pub const OP_NAME: u32 = 5
pub const OP_MEMBER_NAME: u32 = 6
pub const OP_EXTENSION: u32 = 10
pub const OP_EXT_INST_IMPORT: u32 = 11
pub const OP_EXT_INST: u32 = 12
pub const OP_MEMORY_MODEL: u32 = 14
pub const OP_ENTRY_POINT: u32 = 15
pub const OP_EXECUTION_MODE: u32 = 16
pub const OP_CAPABILITY: u32 = 17
pub const OP_TYPE_VOID: u32 = 19
pub const OP_TYPE_BOOL: u32 = 20
pub const OP_TYPE_INT: u32 = 21
pub const OP_TYPE_FLOAT: u32 = 22
pub const OP_TYPE_VECTOR: u32 = 23
pub const OP_TYPE_MATRIX: u32 = 24
pub const OP_TYPE_IMAGE: u32 = 25
pub const OP_TYPE_SAMPLER: u32 = 26
pub const OP_TYPE_SAMPLED_IMAGE: u32 = 27
pub const OP_TYPE_ARRAY: u32 = 28
pub const OP_TYPE_RUNTIME_ARRAY: u32 = 29
pub const OP_TYPE_STRUCT: u32 = 30
pub const OP_TYPE_POINTER: u32 = 32
pub const OP_TYPE_FUNCTION: u32 = 33
pub const OP_CONSTANT_TRUE: u32 = 41
pub const OP_CONSTANT_FALSE: u32 = 42
pub const OP_CONSTANT: u32 = 43
pub const OP_CONSTANT_COMPOSITE: u32 = 44
pub const OP_CONSTANT_NULL: u32 = 46
pub const OP_FUNCTION: u32 = 54
pub const OP_FUNCTION_PARAMETER: u32 = 55
pub const OP_FUNCTION_END: u32 = 56
pub const OP_FUNCTION_CALL: u32 = 57
pub const OP_VARIABLE: u32 = 59
pub const OP_LOAD: u32 = 61
pub const OP_STORE: u32 = 62
pub const OP_ACCESS_CHAIN: u32 = 65
pub const OP_ARRAY_LENGTH: u32 = 68
pub const OP_DECORATE: u32 = 71
pub const OP_MEMBER_DECORATE: u32 = 72
pub const OP_VECTOR_EXTRACT_DYNAMIC: u32 = 77
pub const OP_VECTOR_INSERT_DYNAMIC: u32 = 78
pub const OP_VECTOR_SHUFFLE: u32 = 79
pub const OP_COMPOSITE_CONSTRUCT: u32 = 80
pub const OP_COMPOSITE_EXTRACT: u32 = 81
pub const OP_COMPOSITE_INSERT: u32 = 82
pub const OP_COPY_OBJECT: u32 = 83
pub const OP_TRANSPOSE: u32 = 84
pub const OP_SAMPLED_IMAGE: u32 = 86
pub const OP_IMAGE_SAMPLE_IMPLICIT_LOD: u32 = 87
pub const OP_IMAGE_SAMPLE_EXPLICIT_LOD: u32 = 88
pub const OP_IMAGE_FETCH: u32 = 95
pub const OP_IMAGE_READ: u32 = 98
pub const OP_IMAGE_WRITE: u32 = 99
pub const OP_CONVERT_F_TO_U: u32 = 109
pub const OP_CONVERT_F_TO_S: u32 = 110
pub const OP_CONVERT_S_TO_F: u32 = 111
pub const OP_CONVERT_U_TO_F: u32 = 112
pub const OP_U_CONVERT: u32 = 113
pub const OP_S_CONVERT: u32 = 114
pub const OP_F_CONVERT: u32 = 115
pub const OP_BITCAST: u32 = 124
pub const OP_S_NEGATE: u32 = 126
pub const OP_F_NEGATE: u32 = 127
pub const OP_I_ADD: u32 = 128
pub const OP_F_ADD: u32 = 129
pub const OP_I_SUB: u32 = 130
pub const OP_F_SUB: u32 = 131
pub const OP_I_MUL: u32 = 132
pub const OP_F_MUL: u32 = 133
pub const OP_U_DIV: u32 = 134
pub const OP_S_DIV: u32 = 135
pub const OP_F_DIV: u32 = 136
pub const OP_U_MOD: u32 = 137
pub const OP_S_REM: u32 = 138
pub const OP_S_MOD: u32 = 139
pub const OP_F_REM: u32 = 140
pub const OP_F_MOD: u32 = 141
pub const OP_VECTOR_TIMES_SCALAR: u32 = 142
pub const OP_MATRIX_TIMES_SCALAR: u32 = 143
pub const OP_VECTOR_TIMES_MATRIX: u32 = 144
pub const OP_MATRIX_TIMES_VECTOR: u32 = 145
pub const OP_MATRIX_TIMES_MATRIX: u32 = 146
pub const OP_DOT: u32 = 148
pub const OP_ANY: u32 = 154
pub const OP_ALL: u32 = 155
pub const OP_LOGICAL_EQUAL: u32 = 164
pub const OP_LOGICAL_NOT_EQUAL: u32 = 165
pub const OP_LOGICAL_OR: u32 = 166
pub const OP_LOGICAL_AND: u32 = 167
pub const OP_LOGICAL_NOT: u32 = 168
pub const OP_SELECT: u32 = 169
pub const OP_I_EQUAL: u32 = 170
pub const OP_I_NOT_EQUAL: u32 = 171
pub const OP_U_GREATER_THAN: u32 = 172
pub const OP_S_GREATER_THAN: u32 = 173
pub const OP_U_GREATER_THAN_EQUAL: u32 = 174
pub const OP_S_GREATER_THAN_EQUAL: u32 = 175
pub const OP_U_LESS_THAN: u32 = 176
pub const OP_S_LESS_THAN: u32 = 177
pub const OP_U_LESS_THAN_EQUAL: u32 = 178
pub const OP_S_LESS_THAN_EQUAL: u32 = 179
pub const OP_F_ORD_EQUAL: u32 = 180
pub const OP_F_ORD_NOT_EQUAL: u32 = 182
pub const OP_F_ORD_LESS_THAN: u32 = 184
pub const OP_F_ORD_GREATER_THAN: u32 = 186
pub const OP_F_ORD_LESS_THAN_EQUAL: u32 = 188
pub const OP_F_ORD_GREATER_THAN_EQUAL: u32 = 190
pub const OP_SHIFT_RIGHT_LOGICAL: u32 = 194
pub const OP_SHIFT_RIGHT_ARITHMETIC: u32 = 195
pub const OP_SHIFT_LEFT_LOGICAL: u32 = 196
pub const OP_BITWISE_OR: u32 = 197
pub const OP_BITWISE_XOR: u32 = 198
pub const OP_BITWISE_AND: u32 = 199
pub const OP_NOT: u32 = 200
pub const OP_CONTROL_BARRIER: u32 = 224
pub const OP_MEMORY_BARRIER: u32 = 225
pub const OP_ATOMIC_I_ADD: u32 = 234
pub const OP_PHI: u32 = 245
pub const OP_LOOP_MERGE: u32 = 246
pub const OP_SELECTION_MERGE: u32 = 247
pub const OP_LABEL: u32 = 248
pub const OP_BRANCH: u32 = 249
pub const OP_BRANCH_CONDITIONAL: u32 = 250
pub const OP_SWITCH: u32 = 251
pub const OP_KILL: u32 = 252
pub const OP_RETURN: u32 = 253
pub const OP_RETURN_VALUE: u32 = 254
pub const OP_UNREACHABLE: u32 = 255
pub const OP_GROUP_NON_UNIFORM_I_ADD: u32 = 349
pub const OP_GROUP_NON_UNIFORM_F_ADD: u32 = 350

// ---- operand enumerants (§3.2–§3.31) --------------------------------------------

pub const CAP_MATRIX: u32 = 0
pub const CAP_SHADER: u32 = 1
pub const CAP_FLOAT64: u32 = 10
pub const CAP_INT64: u32 = 11
pub const CAP_INT16: u32 = 22
pub const CAP_STORAGE_IMAGE_WRITE_WITHOUT_FORMAT: u32 = 56
pub const CAP_GROUP_NON_UNIFORM: u32 = 61
pub const CAP_GROUP_NON_UNIFORM_ARITHMETIC: u32 = 63

pub const ADDRESSING_LOGICAL: u32 = 0
pub const MEMORY_GLSL450: u32 = 1

pub const MODEL_VERTEX: u32 = 0
pub const MODEL_FRAGMENT: u32 = 4
pub const MODEL_GLCOMPUTE: u32 = 5

pub const MODE_ORIGIN_UPPER_LEFT: u32 = 7
pub const MODE_LOCAL_SIZE: u32 = 17

pub const SC_UNIFORM_CONSTANT: u32 = 0
pub const SC_INPUT: u32 = 1
pub const SC_UNIFORM: u32 = 2
pub const SC_OUTPUT: u32 = 3
pub const SC_WORKGROUP: u32 = 4
pub const SC_PRIVATE: u32 = 6
pub const SC_FUNCTION: u32 = 7
pub const SC_PUSH_CONSTANT: u32 = 9
pub const SC_STORAGE_BUFFER: u32 = 12

pub const DECO_BLOCK: u32 = 2
pub const DECO_ARRAY_STRIDE: u32 = 6
pub const DECO_MATRIX_STRIDE: u32 = 7
pub const DECO_BUILTIN: u32 = 11
pub const DECO_FLAT: u32 = 14
pub const DECO_NON_WRITABLE: u32 = 24
pub const DECO_LOCATION: u32 = 30
pub const DECO_BINDING: u32 = 33
pub const DECO_DESCRIPTOR_SET: u32 = 34
pub const DECO_OFFSET: u32 = 35
pub const DECO_COL_MAJOR: u32 = 5

pub const BUILTIN_POSITION: u32 = 0
pub const BUILTIN_POINT_SIZE: u32 = 1
pub const BUILTIN_FRAG_COORD: u32 = 15
pub const BUILTIN_NUM_WORKGROUPS: u32 = 24
pub const BUILTIN_WORKGROUP_ID: u32 = 26
pub const BUILTIN_LOCAL_INVOCATION_ID: u32 = 27
pub const BUILTIN_GLOBAL_INVOCATION_ID: u32 = 28
pub const BUILTIN_LOCAL_INVOCATION_INDEX: u32 = 29
pub const BUILTIN_VERTEX_INDEX: u32 = 42
pub const BUILTIN_INSTANCE_INDEX: u32 = 43

pub const SCOPE_DEVICE: u32 = 1
pub const SCOPE_WORKGROUP: u32 = 2
pub const SCOPE_SUBGROUP: u32 = 3
pub const SEM_ACQUIRE_RELEASE: u32 = 0x8
pub const SEM_UNIFORM_MEMORY: u32 = 0x40
pub const SEM_WORKGROUP_MEMORY: u32 = 0x100

pub const DIM_2D: u32 = 1
pub const FORMAT_UNKNOWN: u32 = 0
pub const GROUP_REDUCE: u32 = 0

// GLSL.std.450's instructions (the extended set's numbers).
pub const GLSL_ROUND: u32 = 1
pub const GLSL_TRUNC: u32 = 3
pub const GLSL_FABS: u32 = 4
pub const GLSL_SABS: u32 = 5
pub const GLSL_FSIGN: u32 = 6
pub const GLSL_FLOOR: u32 = 8
pub const GLSL_CEIL: u32 = 9
pub const GLSL_FRACT: u32 = 10
pub const GLSL_SIN: u32 = 13
pub const GLSL_COS: u32 = 14
pub const GLSL_TAN: u32 = 15
pub const GLSL_ATAN2: u32 = 25
pub const GLSL_POW: u32 = 26
pub const GLSL_EXP: u32 = 27
pub const GLSL_LOG: u32 = 28
pub const GLSL_SQRT: u32 = 31
pub const GLSL_INVERSE_SQRT: u32 = 32
pub const GLSL_FMIN: u32 = 37
pub const GLSL_UMIN: u32 = 38
pub const GLSL_SMIN: u32 = 39
pub const GLSL_FMAX: u32 = 40
pub const GLSL_UMAX: u32 = 41
pub const GLSL_SMAX: u32 = 42
pub const GLSL_FCLAMP: u32 = 43
pub const GLSL_UCLAMP: u32 = 44
pub const GLSL_SCLAMP: u32 = 45
pub const GLSL_FMIX: u32 = 46
pub const GLSL_STEP: u32 = 48
pub const GLSL_SMOOTHSTEP: u32 = 49
pub const GLSL_FMA: u32 = 50
pub const GLSL_LENGTH: u32 = 66
pub const GLSL_DISTANCE: u32 = 67
pub const GLSL_CROSS: u32 = 68
pub const GLSL_NORMALIZE: u32 = 69
pub const GLSL_REFLECT: u32 = 71

// ---- the module ----------------------------------------------------------------

// A type or constant made once: its opcode and operands, its id.
pub struct Key {
    pub words: [u32; ..12],
    pub id: u32,
}

pub struct Module {
    pub caps: Words,      // OpCapability
    pub exts: Words,      // OpExtension, OpExtInstImport
    pub model: Words,     // OpMemoryModel
    pub entries: Words,   // OpEntryPoint
    pub modes: Words,     // OpExecutionMode
    pub debug: Words,     // OpName, OpMemberName
    pub annot: Words,     // OpDecorate, OpMemberDecorate
    pub globals: Words,   // types, constants, global OpVariables
    pub code: Words,      // functions
    pub vars: Words,      // the current function's OpVariables, put after its first label
    pub body: Words,      // the rest of the current function
    pub bound: u32,       // the next id
    pub glsl: u32,        // GLSL.std.450's import, 0 before it is wanted
    pub keys: [Key; ..1024],
    pub in_fn: bool,
}

#[comptime]
pub fn new() -> Module {
    var m = Module {
        caps: [],
        exts: [],
        model: [],
        entries: [],
        modes: [],
        debug: [],
        annot: [],
        globals: [],
        code: [],
        vars: [],
        body: [],
        bound: 1,
        glsl: 0,
        keys: [],
        in_fn: false,
    }
    capability(&mut m, CAP_SHADER)
    put(&mut m.model, OP_MEMORY_MODEL, &[ADDRESSING_LOGICAL, MEMORY_GLSL450])
    m
}

// A fresh id.
#[comptime]
pub fn id(m: &mut Module) -> u32 {
    let r = m.bound
    m.bound += 1
    r
}

// One instruction, (word count << 16 | opcode) then its operands.
#[comptime]
pub fn put(sec: &mut Words, op: u32, operands: &[u32]) {
    sec.push(((operands.len() as u32 + 1) << 16) | op)
    for w in operands {
        sec.push(w)
    }
}

// A literal string's words: its bytes, a NUL, zero padding to a word.
#[comptime]
pub fn put_string(ops: &mut [u32; ..64], s: &[u8]) {
    var w: u32 = 0
    var k: u32 = 0
    for c in s {
        w = w | (c as u32) << (8 * k)
        k += 1
        if k == 4 {
            ops.push(w)
            w = 0
            k = 0
        }
    }
    ops.push(w)
}

#[comptime]
pub fn capability(m: &mut Module, cap: u32) {
    var i: usize = 0
    while i < m.caps.len() {
        if m.caps[i + 1] == cap {
            return
        }
        i += 2
    }
    put(&mut m.caps, OP_CAPABILITY, &[cap])
}

// The GLSL.std.450 import's id, made the first time it is wanted.
#[comptime]
pub fn glsl(m: &mut Module) -> u32 {
    if m.glsl == 0 {
        m.glsl = id(m)
        var ops: [u32; ..64] = [m.glsl]
        put_string(&mut ops, "GLSL.std.450")
        put(&mut m.exts, OP_EXT_INST_IMPORT, &ops)
    }
    m.glsl
}

#[comptime]
pub fn entry_point(m: &mut Module, model: u32, f: u32, name: &[u8], iface: &[u32]) {
    var ops: [u32; ..64] = [model, f]
    put_string(&mut ops, name)
    for v in iface {
        ops.push(v)
    }
    put(&mut m.entries, OP_ENTRY_POINT, &ops)
}

#[comptime]
pub fn exec_mode(m: &mut Module, f: u32, mode: u32, lits: &[u32]) {
    var ops: [u32; ..8] = [f, mode]
    for l in lits {
        ops.push(l)
    }
    put(&mut m.modes, OP_EXECUTION_MODE, &ops)
}

#[comptime]
pub fn name(m: &mut Module, target: u32, s: &[u8]) {
    var ops: [u32; ..64] = [target]
    put_string(&mut ops, s)
    put(&mut m.debug, OP_NAME, &ops)
}

#[comptime]
pub fn member_name(m: &mut Module, ty: u32, member: u32, s: &[u8]) {
    var ops: [u32; ..64] = [ty, member]
    put_string(&mut ops, s)
    put(&mut m.debug, OP_MEMBER_NAME, &ops)
}

#[comptime]
pub fn decorate(m: &mut Module, target: u32, deco: u32, lits: &[u32]) {
    var ops: [u32; ..8] = [target, deco]
    for l in lits {
        ops.push(l)
    }
    put(&mut m.annot, OP_DECORATE, &ops)
}

#[comptime]
pub fn member_decorate(m: &mut Module, ty: u32, member: u32, deco: u32, lits: &[u32]) {
    var ops: [u32; ..8] = [ty, member, deco]
    for l in lits {
        ops.push(l)
    }
    put(&mut m.annot, OP_MEMBER_DECORATE, &ops)
}

// ---- types and constants ---------------------------------------------------------

// The id of the type or constant op(operands) with result id first
// (types) or after the result type (constants, `typed`): an existing one
// when the same was made before, else a new one in the globals.
#[comptime]
fn made(m: &mut Module, op: u32, rtype: u32, operands: &[u32]) -> u32 {
    var k: [u32; ..12] = [op, rtype]
    for w in operands {
        k.push(w)
    }
    // by index: a for over m.keys would copy every key first
    for ki in 0..m.keys.len() {
        let e = &m.keys[ki]
        if e.words.len() == k.len() {
            var same = true
            var i: usize = 0
            while same && i < k.len() {
                same = e.words[i] == k[i]
                i += 1
            }
            if same {
                return e.id
            }
        }
    }
    let r = id(m)
    var ops: [u32; ..16] = []
    if rtype != 0 {
        ops.push(rtype)
    }
    ops.push(r)
    for w in operands {
        ops.push(w)
    }
    put(&mut m.globals, op, &ops)
    m.keys.push(Key { words: k, id: r })
    r
}

#[comptime]
pub fn t_void(m: &mut Module) -> u32 { made(m, OP_TYPE_VOID, 0, &[]) }

#[comptime]
pub fn t_bool(m: &mut Module) -> u32 { made(m, OP_TYPE_BOOL, 0, &[]) }

#[comptime]
pub fn t_int(m: &mut Module, width: u32, signed: bool) -> u32 {
    if width == 64 {
        capability(m, CAP_INT64)
    } else if width == 16 {
        capability(m, CAP_INT16)
    }
    made(m, OP_TYPE_INT, 0, &[width, if signed { 1 } else { 0 }])
}

#[comptime]
pub fn t_u32(m: &mut Module) -> u32 { t_int(m, 32, false) }

#[comptime]
pub fn t_i32(m: &mut Module) -> u32 { t_int(m, 32, true) }

#[comptime]
pub fn t_float(m: &mut Module, width: u32) -> u32 {
    if width == 64 {
        capability(m, CAP_FLOAT64)
    }
    made(m, OP_TYPE_FLOAT, 0, &[width])
}

#[comptime]
pub fn t_f32(m: &mut Module) -> u32 { t_float(m, 32) }

#[comptime]
pub fn t_vec(m: &mut Module, comp: u32, n: u32) -> u32 { made(m, OP_TYPE_VECTOR, 0, &[comp, n]) }

// A matrix of `cols` columns, each a vector type.
#[comptime]
pub fn t_mat(m: &mut Module, col: u32, cols: u32) -> u32 {
    capability(m, CAP_MATRIX)
    made(m, OP_TYPE_MATRIX, 0, &[col, cols])
}

// An array of n elements (n a constant's id, as the specification has it).
#[comptime]
pub fn t_array(m: &mut Module, elem: u32, n: u32) -> u32 {
    let len = c_u32(m, n)
    made(m, OP_TYPE_ARRAY, 0, &[elem, len])
}

#[comptime]
pub fn t_rtarray(m: &mut Module, elem: u32) -> u32 { made(m, OP_TYPE_RUNTIME_ARRAY, 0, &[elem]) }

// A struct: never shared with another of the same members, since its
// decorations (Block, the offsets) belong to it.
#[comptime]
pub fn t_struct(m: &mut Module, members: &[u32]) -> u32 {
    let r = id(m)
    var ops: [u32; ..64] = [r]
    for t in members {
        ops.push(t)
    }
    put(&mut m.globals, OP_TYPE_STRUCT, &ops)
    r
}

#[comptime]
pub fn t_ptr(m: &mut Module, sc: u32, ty: u32) -> u32 { made(m, OP_TYPE_POINTER, 0, &[sc, ty]) }

#[comptime]
pub fn t_fn(m: &mut Module, ret: u32, params: &[u32]) -> u32 {
    var ops: [u32; ..10] = [ret]
    for p in params {
        ops.push(p)
    }
    made(m, OP_TYPE_FUNCTION, 0, &ops)
}

#[comptime]
pub fn t_image(m: &mut Module, sampled_ty: u32, sampled: u32, format: u32) -> u32 {
    made(m, OP_TYPE_IMAGE, 0, &[sampled_ty, DIM_2D, 0, 0, 0, sampled, format])
}

#[comptime]
pub fn t_sampler(m: &mut Module) -> u32 { made(m, OP_TYPE_SAMPLER, 0, &[]) }

#[comptime]
pub fn t_sampled_image(m: &mut Module, image: u32) -> u32 { made(m, OP_TYPE_SAMPLED_IMAGE, 0, &[image]) }

#[comptime]
pub fn c_u32(m: &mut Module, v: u32) -> u32 {
    let t = t_u32(m)
    made(m, OP_CONSTANT, t, &[v])
}

#[comptime]
pub fn c_i32(m: &mut Module, v: u32) -> u32 {
    let t = t_i32(m)
    made(m, OP_CONSTANT, t, &[v])
}

// An f32 constant from its bits (the comptime interpreter has no floats:
// decimal.mt makes the bits from a literal's text).
#[comptime]
pub fn c_f32(m: &mut Module, bits: u32) -> u32 {
    let t = t_f32(m)
    made(m, OP_CONSTANT, t, &[bits])
}

#[comptime]
pub fn c_bool(m: &mut Module, v: bool) -> u32 {
    let t = t_bool(m)
    made(m, if v { OP_CONSTANT_TRUE } else { OP_CONSTANT_FALSE }, t, &[])
}

#[comptime]
pub fn c_composite(m: &mut Module, ty: u32, parts: &[u32]) -> u32 { made(m, OP_CONSTANT_COMPOSITE, ty, parts) }

#[comptime]
pub fn c_null(m: &mut Module, ty: u32) -> u32 { made(m, OP_CONSTANT_NULL, ty, &[]) }

// A global variable of storage class sc (its pointer type made here).
#[comptime]
pub fn global(m: &mut Module, sc: u32, ty: u32) -> u32 {
    let p = t_ptr(m, sc, ty)
    let r = id(m)
    put(&mut m.globals, OP_VARIABLE, &[p, r, sc])
    r
}

// ---- functions -------------------------------------------------------------------

// Begins a function of type `fty` returning `ret`, and its first block:
// its id.
#[comptime]
pub fn begin_fn(m: &mut Module, ret: u32, fty: u32) -> u32 {
    let f = id(m)
    put(&mut m.code, OP_FUNCTION, &[ret, f, 0, fty])
    let l = id(m)
    put(&mut m.code, OP_LABEL, &[l])
    m.in_fn = true
    f
}

// A variable of the current function (storage class Function): kept
// apart and put at the top of its first block when the function ends, as
// §2.4 requires. The function's instructions after them are `body`.
#[comptime]
pub fn local(m: &mut Module, ty: u32) -> u32 {
    let p = t_ptr(m, SC_FUNCTION, ty)
    let r = id(m)
    put(&mut m.vars, OP_VARIABLE, &[p, r, SC_FUNCTION])
    r
}

#[comptime]
pub fn end_fn(m: &mut Module) {
    for w in m.vars {
        m.code.push(w)
    }
    for w in m.body {
        m.code.push(w)
    }
    m.vars.clear()
    m.body.clear()
    put(&mut m.code, OP_FUNCTION_END, &[])
    m.in_fn = false
}

// An instruction with a result: its id.
#[comptime]
pub fn op(m: &mut Module, opcode: u32, rtype: u32, operands: &[u32]) -> u32 {
    let r = id(m)
    var ops: [u32; ..64] = [rtype, r]
    for w in operands {
        ops.push(w)
    }
    put(&mut m.body, opcode, &ops)
    r
}

// An instruction with no result.
#[comptime]
pub fn op_void(m: &mut Module, opcode: u32, operands: &[u32]) {
    put(&mut m.body, opcode, operands)
}

// An instruction of GLSL.std.450.
#[comptime]
pub fn ext(m: &mut Module, rtype: u32, inst: u32, args: &[u32]) -> u32 {
    let set = glsl(m)
    var ops: [u32; ..8] = [set, inst]
    for a in args {
        ops.push(a)
    }
    op(m, OP_EXT_INST, rtype, &ops)
}

// A new block: its label, put now.
#[comptime]
pub fn label(m: &mut Module, l: u32) {
    put(&mut m.body, OP_LABEL, &[l])
}

// ---- the binary ------------------------------------------------------------------

// The module's words: the header (§2.3), then the sections in order.
#[comptime]
pub fn words(m: &Module) -> Words {
    var w: Words = [MAGIC, VERSION, GENERATOR, m.bound, 0]
    for x in m.caps {
        w.push(x)
    }
    for x in m.exts {
        w.push(x)
    }
    for x in m.model {
        w.push(x)
    }
    for x in m.entries {
        w.push(x)
    }
    for x in m.modes {
        w.push(x)
    }
    for x in m.debug {
        w.push(x)
    }
    for x in m.annot {
        w.push(x)
    }
    for x in m.globals {
        w.push(x)
    }
    for x in m.code {
        w.push(x)
    }
    w
}
