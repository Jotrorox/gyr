// std.shader: the lane AST (docs/shader.md §9), what the engines read.
//
// Everything is in flat tables of one Lanes value, linked by u16 indices
// (NONE: none); a Range is first, len into a table. Children come before
// their parent in stmts and exprs; a block's statements are contiguous in
// kids. Every expression has a type, an index into types, and every
// conversion the parser made is written out (Splat, an integer literal's
// f32 bits). The Header is what the compiler hands parse(): the bindings,
// the stage headers and the types and fields of the gpu structs they
// reach; Lanes begins with the same tables and adds the bodies.

pub const NONE: u16 = 0xFFFF
pub const MAX_TYPES: usize = 64       // distinct types of one shader
pub const MAX_FIELDS: usize = 128     // fields of its gpu structs
pub const MAX_STRUCTS: usize = 16     // its gpu structs
pub const MAX_BINDINGS: usize = 16
pub const MAX_STAGES: usize = 8
pub const MAX_PARAMS: usize = 64      // stage inputs, all stages
pub const MAX_VARYINGS: usize = 16
pub const MAX_STMTS: usize = 512
pub const MAX_EXPRS: usize = 1024
pub const MAX_ARGS: usize = 512
pub const MAX_LITS: usize = 256
pub const MAX_LOCALS: usize = 64
pub const MAX_ARMS: usize = 64
pub const MAX_PATS: usize = 128
pub const MAX_NEST: u32 = 12          // blocks and parentheses open at once

pub struct Range {
    pub first: u16,
    pub len: u16,
}

// The statements kids[first .. first + len].
pub struct Block {
    pub first: u16,
    pub len: u16,
}

// ---- types (§9.1) ------------------------------------------------------------

pub enum Scalar { Bool, I32, U32, F32, Q(u8, u8) }   // Q(I, F): q<I,F>, I + F bits

pub enum Format { F32x4, U8x4, F32, U32 }

pub enum T {
    Void,
    Scalar(Scalar),
    Vec(Scalar, u8),     // simd<S, N>, N 2..4
    Mat(u8, u8),         // mat<f32, N, M>: N columns of simd<f32, M>
    Array(u16, u32),     // element type, length; 0: a storage binding's runtime length
    Struct(u16),         // structs[k]
    Position,            // a vertex stage's result: clip and the stage's varyings
    Texture(Format),
    Sampler,
}

// std430: size, alignment; stride: an array's element stride, a matrix's
// column stride (else 0).
pub struct Type {
    pub t: T,
    pub size: u32,
    pub align: u32,
    pub stride: u32,
}

pub struct Field {
    pub name: [u8; ..40],
    pub ty: u16,
    pub offset: u32,
    pub sp: Span,
}

pub struct Struct {
    pub name: [u8; ..40],
    pub fields: Range,
    pub size: u32,
    pub align: u32,
    pub sp: Span,
}

// ---- bindings, stages, varyings (§9.2) ---------------------------------------

pub enum BindKind { Uniform, Storage, Texture, Sampler, Push }

pub struct Binding {
    pub name: [u8; ..40],
    pub kind: BindKind,
    pub ty: u16,          // uniform, push: the struct; storage: Array(elem, 0); texture: Texture(f); sampler: Sampler
    pub writable: bool,   // storage [T] (not &[T]); a texture some stage writes
    pub set: u8,          // descriptor set (0)
    pub slot: u8,         // binding number (push: 0)
    pub sampled: bool,    // a texture sample() reads (else a storage texture)
    pub sp: Span,
}

pub enum StageKind { Compute, Vertex, Fragment }

pub enum Builtin { Varying, Id, LocalId, WorkgroupId, Instance, Vertex, Pixel }

pub struct Param {
    pub name: [u8; ..40],
    pub ty: u16,
    pub builtin: Builtin,
    pub location: u8,     // a fragment varying's location; 0xFF for a built-in
    pub sp: Span,
}

pub struct Stage {
    pub name: [u8; ..40],
    pub kind: StageKind,
    pub sp: Span,
    pub workgroup: u32,   // compute: invocations a group; 0 otherwise
    pub params: Range,    // into params
    pub result: u16,      // Void, Position, Vec(F32, 4)
    pub first: u16,       // the body's tokens (the Header's)
    pub count: u16,
    pub body: Block,      // the Lanes'
    pub reads: u32,       // bit k: binding k read by this stage
    pub writes: u32,      // bit k: binding k written
    pub outs: u32,        // vertex: bit k: varying k in its Position
}

pub struct Varying {
    pub name: [u8; ..40],
    pub ty: u16,
    pub sp: Span,         // its first @name
}

pub struct Header {
    pub name: [u8; ..40],
    pub sp: Span,
    pub fpu32: bool,       // the target computes in f32 (its CAPS.fpu32; a host does)
    pub gpu: bool,         // the program loads std.gpu: a storage binding takes a gpu.Buffer on every engine
    pub types: [Type; ..MAX_TYPES],
    pub fields: [Field; ..MAX_FIELDS],
    pub structs: [Struct; ..MAX_STRUCTS],
    pub bindings: [Binding; ..MAX_BINDINGS],
    pub stages: [Stage; ..MAX_STAGES],
    pub params: [Param; ..MAX_PARAMS],
}

// ---- statements and expressions (§9.3) ---------------------------------------

pub enum Un { Neg, Not, Inv }

pub enum Bin { Add, Sub, Mul, Div, Rem, And, Or, Xor, Shl, Shr, Eq, Ne, Lt, Le, Gt, Ge, LAnd, LOr }

pub enum Intr {
    Dot, Cross, Normalize, Length, Mix, Sin, Cos, Sqrt, Abs, Floor, Min, Max, Clamp,
    Sample, Read, Write, AtomicAdd, Barrier, SubgroupSum,
}

pub enum E {
    Lit(u16),               // lits[k]
    Local(u16),             // locals[k]
    Param(u16),             // params[k]
    Bind(u8),               // bindings[k]
    Field(u16, u16),        // a struct value, fields[k]
    Swizzle(u16, u8, u8),   // a vector, count 1..4, lanes: lane j is (sel >> 2j) & 3
    Index(u16, u16),        // an array, matrix or storage buffer; the index
    Len(u8),                // bindings[k]'s element count
    Unary(Un, u16),
    Binary(Bin, u16, u16),
    Convert(u16),           // `as`: to the expression's type
    Splat(u16),             // a scalar to every lane of the expression's vector type
    Construct(Range),       // args: lanes, columns, elements, or a struct's fields in order
    Call(Intr, Range),      // args
    Position(Range),        // args: clip, then the stage's varyings in index order
}

// bits: a bool 0 or 1, an i32 its two's complement in 32 bits, a u32 its
// value, an f32 its IEEE bits, a q its raw value in I + F bits; text: how
// the dump prints it and what a source-emitting engine writes.
pub struct Lit {
    pub bits: u64,
    pub text: [u8; ..40],
}

pub struct Expr {
    pub e: E,
    pub ty: u16,
    pub sp: Span,
}

pub enum S {
    Let(u16, u16),               // local, value
    Assign(u16, u16),            // place, value
    AssignOp(Bin, u16, u16),     // place op= value
    Eval(u16),
    If(u16, Block, Block),       // condition, then, else (len 0: none)
    For(u16, u16, u16, Block),   // counter local, from, to (exclusive), body
    Match(u16, Range),           // scrutinee, arms
    Return(u16),                 // value; NONE in a compute stage
    Break,
    Continue,
}

pub struct Arm {
    pub pats: Range,     // into pats: the values, in the scrutinee's type
    pub default: bool,   // `_`
    pub body: Block,
    pub sp: Span,
}

pub struct Stmt {
    pub s: S,
    pub sp: Span,
}

pub struct Local {
    pub name: [u8; ..40],
    pub ty: u16,
    pub mutable: bool,
    pub sp: Span,
}

pub struct Lanes {
    pub types: [Type; ..MAX_TYPES],
    pub fields: [Field; ..MAX_FIELDS],
    pub structs: [Struct; ..MAX_STRUCTS],
    pub bindings: [Binding; ..MAX_BINDINGS],
    pub stages: [Stage; ..MAX_STAGES],
    pub params: [Param; ..MAX_PARAMS],
    pub varyings: [Varying; ..MAX_VARYINGS],
    pub stmts: [Stmt; ..MAX_STMTS],
    pub kids: [u16; ..MAX_STMTS],
    pub exprs: [Expr; ..MAX_EXPRS],
    pub args: [u16; ..MAX_ARGS],
    pub lits: [Lit; ..MAX_LITS],
    pub locals: [Local; ..MAX_LOCALS],
    pub arms: [Arm; ..MAX_ARMS],
    pub pats: [u64; ..MAX_PATS],
}

// ---- types: helpers the parser and the engines share --------------------------

#[comptime]
pub fn same_scalar(a: Scalar, b: Scalar) -> bool {
    match a {
        Scalar.Q(i, f) => match b {
            Scalar.Q(j, g) => i == j && f == g,
            _ => false,
        },
        _ => a == b,
    }
}

#[comptime]
pub fn same_t(a: T, b: T) -> bool {
    match a {
        T.Void => match b { T.Void => true, _ => false },
        T.Scalar(s) => match b { T.Scalar(r) => same_scalar(s, r), _ => false },
        T.Vec(s, n) => match b { T.Vec(r, m) => n == m && same_scalar(s, r), _ => false },
        T.Mat(n, m) => match b { T.Mat(k, j) => n == k && m == j, _ => false },
        T.Array(e, n) => match b { T.Array(f, k) => e == f && n == k, _ => false },
        T.Struct(k) => match b { T.Struct(j) => k == j, _ => false },
        T.Position => match b { T.Position => true, _ => false },
        T.Texture(f) => match b { T.Texture(g) => f == g, _ => false },
        T.Sampler => match b { T.Sampler => true, _ => false },
    }
}

// A scalar's bytes in std430.
#[comptime]
pub fn scalar_size(s: Scalar) -> u32 {
    match s {
        Scalar.Q(i, f) => ((i as u32) + (f as u32)) / 8,
        _ => 4,
    }
}

// The std430 size, alignment and stride of t, given the table it indexes.
#[comptime]
pub fn layout(types: &[Type; ..MAX_TYPES], structs: &[Struct; ..MAX_STRUCTS], t: T) -> Type {
    match t {
        T.Scalar(s) => Type { t: t, size: scalar_size(s), align: scalar_size(s), stride: 0 },
        T.Vec(s, n) => {
            let e = scalar_size(s)
            let a = if n == 2 { 2 * e } else { 4 * e }
            Type { t: t, size: e * (n as u32), align: a, stride: 0 }
        }
        T.Mat(n, m) => {
            let col = if m == 2 { 8 } else { 16 }
            Type { t: t, size: col * (n as u32), align: col, stride: col }
        }
        T.Array(e, n) => {
            let et = &types[e as usize]
            var st = et.size
            if st % et.align != 0 {
                st = st + et.align - st % et.align
            }
            Type { t: t, size: st * n, align: et.align, stride: st }
        }
        T.Struct(k) => Type { t: t, size: structs[k as usize].size, align: structs[k as usize].align, stride: 0 },
        _ => Type { t: t, size: 0, align: 1, stride: 0 },
    }
}
