# SIMD, `#[dispatch]` and `f64` — the specification of `src/simd.c`

Phase 4 task 77. This file is the spec of:

- the types `simd<T, N>` and `mask<T, N>` (`src/types.c`), the type
  functions `Simd(T, N)` and `Mask(T, N)` of `std.simd` (`std/simd/`) and
  the rule that lets a function whose result is `type` be called where a
  type is written (§2);
- what the checker accepts of them (`src/check.c`, §3) and how lowering
  makes IR of it (`src/ir_lower.c`, the intrinsic `simd`, §4);
- the stage `simd` (`src/simd.c`, `pass_simd`): the lowering tables of
  each instruction set, the split of a vector wider than the set's
  registers, and the scalar fallback for a shape or an operation a table
  lacks, which `mote size --why` reports (§5);
- the AArch64 backend's NEON selection (`src/a64_simd.c`, the register
  class `A64C_V128`, §6) and the x86-64 backend's SSE2, SSE4.2 and AVX2
  selection (`src/x64_simd.c`, XMM and YMM registers, §7);
- `#[dispatch(…)]` (§8: `simd_check`, `synth_dispatcher` in
  `src/ir_lower.c`, the intrinsics `cpu` and `call_ptr`), `std.cpu`'s
  `require` and `has` (`std/cpu/`), `[cpu] require` (§9), and the CPU
  feature query of each host's runtime (`__mote_cpu`, `src/a64_rt.c`,
  `src/x64_rt.c`);
- `f64` (§10);
- the SIMD line counter, its C fixture and the measurements (§11);
- the stage `vectorize` (`src/vectorize.c`, `pass_vectorize`, §12):
  counted loops made SIMD code, and the bounds checks of counted loops
  proven once in a guard before the loop, on a host at `opt = "speed"`.

When the code and this file disagree, the code is wrong or this file is
changed first, in the same commit.

## 1. The model

doc.pdf: "`std.simd.Simd(f32, 8)` is a comptime type function; arithmetic
is elementwise, comparisons give a mask, and `select`, `shuffle`,
`reduce_add`, `load`, `store`, `gather` lower to one instruction where the
ISA has it and to a loop where it does not (so `simd<q<8,8>, 4>` is legal
on a Cortex-M0+ and becomes four scalar operations)."

A SIMD value is a value like any other: a register of the IR (§4), passed
and returned through memory at a call (§4.3). Which instructions it
becomes is decided late, by the stage `simd` (§5), per function and per
instruction set: the same IR is a single NEON instruction on AArch64, two
SSE2 instructions on x86-64 when the vector is 256 bits wide, one AVX2
instruction in a `#[dispatch]` body compiled for `avx2`, and one scalar
operation per lane on the RP2350. Nothing in the language depends on the
target: every operation exists on every target, and only its cost
changes. `mote size --why FN` says which operations of FN fell back to
scalar code and why (§5.5).

## 2. Types

### 2.1 `simd<T, N>` and `mask<T, N>`

`simd<T, N>` is a built-in type name with a lane type and a constant:

- `T`, the lane type, is an integer of 8, 16, 32 or 64 bits (`u8` …
  `i64`; `usize` and `isize` too, which are the target's width), a
  `q<I,F>` (its raw integer, docs/bytes.md §4), `f32` or `f64`. A
  byte-order integer, `varint`, `bool` or anything else is refused:
  `simd<T, N> takes a lane type that is an integer, a q<I,F>, f32 or f64,
  not bool`.
- `N`, the lanes, is a power of two from 2 to 64, and `N × size(T)` is at
  most 64 bytes: `simd<T, N> takes N lanes, a power of two from 2 to 64,
  and at most 64 bytes in all; simd<u64, 16> is 128`.

A value is its N lanes, lane 0 first, in memory as `[T; N]`; its
alignment is its size up to 16 (a `simd<u8, 32>` is 32 bytes aligned to
16). `type_str` prints `simd<u8, 16>`.

`mask<T, N>` is what a comparison of two `simd<T, N>` gives: N lanes of
T's width, each all ones (true) or all zeros (false), laid out as
`simd<T, N>`. It is a type of its own (`TY_SIMD` with `SIMD_MASK`), written
in signatures as `mask<T, N>`; `m.bits()` gives its lanes as unsigned
integers of T's width (`simd<u8, 16>` for a `mask<u8, 16>`), the same
bits (§3.3).

Both are generic in `N` like an array: `fn f<const N: usize>(v: simd<u8,
N>)` is monomorphised per N (`subst`, `unify`).

On a part a `simd` value with `f32` lanes needs `CAPS.fpu32` and with
`f64` lanes `CAPS.fpu64`, as the scalar types do (§10); the lanes'
type is refused where the scalar would be.

### 2.2 Type functions: `Simd(T, N)`

doc.pdf writes `std.simd.Simd(f32, 8)`. A call written where a type is
expected (a type alias, a binding's or parameter's type, a field's) of a
function whose result is `type` and whose body is one type expression is
evaluated by the checker: its parameters (`T: type`, `N: usize`) are bound
to the arguments (types and constants), and the body's type expression is
the type. std.simd declares

```
pub fn Simd(T: type, N: usize) -> type { simd<T, N> }
pub fn Mask(T: type, N: usize) -> type { mask<T, N> }
```

so `type Bytes = simd.Simd(u8, 16)` is `simd<u8, 16>`. A type function
may call another; the depth is limited to `TYPE_FN_DEPTH` (8), with an
error naming it. A body the checker cannot read as a type (statements,
an array written as an expression such as `[T; ..N]`) leaves the type
unknown, as every such call's was before (`TY_ERROR`, which matches
anything; test/roots' stand-in `fn Pool(T: type, N: usize) -> type`
relies on it). The comptime interpreter's `const T: type = buffer(4)`
(docs/comptime.md) is unchanged.

## 3. What the checker accepts

### 3.1 Operators

On two `simd<T, N>` of the same type (or one and a lane value or literal,
which is splatted to every lane):

| operators | lanes | result |
|---|---|---|
| `+%` `-%` `*%` | integers, `q` (`*%` integers only) | `simd<T, N>`, wrapping per lane |
| `+` `-` `*` `/` | `f32`, `f64` | `simd<T, N>`, IEEE per lane |
| `&` `\|` `^` | integers; masks | the same type |
| `<<` `>>` | integers, by a scalar integer count below T's width | `simd<T, N>` (`>>` arithmetic for signed lanes) |
| `==` `!=` `<` `<=` `>` `>=` | all | `mask<T, N>` |
| unary `-` | signed integers (wrapping), floats | `simd<T, N>` |
| unary `~` | integers (bitwise) | `simd<T, N>` |
| unary `!` | masks | the same mask |

`+`, `-` and `*` on integer lanes are refused with a hint: `simd<u8, 16>'s
integer lanes wrap: write +% (a SIMD lane does not trap on overflow)`.
Mote's integers trap on overflow; a vector instruction cannot, so the
operator says it wraps. A shift count is checked as a scalar shift's is
(`check_shift`, the count below T's width). A compound assignment
(`acc -%= m.bits()`) is the operator and the store.

### 3.2 Associated functions

On a simd type (`V.f(…)`, V a `simd<T, N>` named directly or through an
alias):

| call | gives |
|---|---|
| `V.splat(x)` | every lane `x: T` |
| `V.from(a)` | the lanes of `a: [T; N]` |
| `V.load(s, i)` | lanes `s[i] .. s[i + N]` of `s: &[T]` (the bounds check: `check_le N, len`, then `check_le i, len − N`) |
| `V.gather(s, idx)` | lane k is `s[idx.lane(k)]`, `idx: simd<u32, N>` (one bounds check: `idx.reduce_max() < s.len()`) |

The `s` of `V.load`, `V.gather` and `v.store` is a slice of T, or a
reference to a fixed `[T; N]`, which is taken as it is: no slice is made
of it and its length is a constant.

### 3.3 Methods

| method | of | gives |
|---|---|---|
| `v.lane(i)` | simd | lane `i: T`, `i` a constant below N |
| `v.with_lane(i, x)` | simd | `v` with lane `i` (constant) replaced by `x` |
| `v.store(s, i)` | simd | writes lanes to `s[i] .. s[i + N]` of `s: &mut [T]` (the bounds check of `load`) |
| `v.to_array()` | simd | `[T; N]` |
| `v.min(w)`, `v.max(w)` | simd | lane-wise minimum and maximum |
| `v.reduce_add()` | simd | `T`: the lanes' sum, wrapping for integers (for float lanes the order of the additions is the instruction set's: pairwise on NEON, lane by lane in the scalar fallback) |
| `v.reduce_min()`, `reduce_max()` | simd | `T` |
| `v.reduce_and()`, `reduce_or()`, `reduce_xor()` | integer simd | `T` |
| `v.sum()` | integer simd | the exact sum as `u64` for unsigned lanes, `i64` for signed and `q` ones, modulo 2^64 for 64-bit lanes |
| `v.shuffle(idx)` | simd | lane k is `v.lane(idx[k])`; `idx` a constant `[N]` array of lane numbers below N |
| `acc.dot_add(a, b)` | `simd<u32, M>` with `a`, `b`: `simd<u8, 4M>` | lane k of acc plus the sum of the four products of lanes 4k .. 4k+3 of a and b (wrapping) |
| `m.select(a, b)` | mask | lane k of `a` where lane k of m is true, else of `b` |
| `m.any()`, `m.all()` | mask | `bool` |
| `m.count()` | mask | `u32`: the true lanes |
| `m.bits()` | mask | `simd<uK, N>` of T's width K: all ones or zero |

A method or operator the table above does not list is an error naming the
type: `simd<u8, 16> has no method 'sqrt'`.

## 4. IR

### 4.1 Values

A `simd<T, N>` or `mask<T, N>` is a scalar of the IR (`ir_is_scalar`): a
register holds it, `load` and `store` move it whole through a reference
to it (`&S simd<T, N>`), a slot or a static holds its bytes. A reference
to its first lane becomes one to the vector by `cast` (the same address,
docs/ir.md §2). An immediate is never a vector: a constant vector is a
`splat` or `from`.

### 4.2 The intrinsic `simd`

Every SIMD operation is `intrinsic simd.OP(…)`, the operation in the
suffix and in `k` (`enum simd_op` of `src/simd.h`):

| OP | operands | result |
|---|---|---|
| `splat` | `x: T` | V |
| `add` `sub` `mul` `div` `and` `or` `xor` `min` `max` | `a: V, b: V` | V |
| `neg` `not` | `a: V` | V |
| `shl` `shr` | `a: V, n: u32` (register or immediate) | V |
| `eq` `ne` `lt` `le` `gt` `ge` | `a: V, b: V` | `mask<T, N>` (of masks: the mask type) |
| `select` | `m: M, a: V, b: V` | V |
| `bits` | `m: M` | `simd<uK, N>` |
| `lane` | `a: V, i` (immediate) | T |
| `with_lane` | `a: V, i` (immediate), `x: T` | V |
| `shuffle` | `a: V, i0, …, iN−1` (immediates) | V |
| `reduce_add` `reduce_min` `reduce_max` `reduce_and` `reduce_or` `reduce_xor` | `a: V` | T |
| `sum` | `a: V` | `u64` or `i64` |
| `any` `all` | `m: M` | `bool` |
| `count` | `m: M` | `u32` |
| `dot_add` | `acc: simd<u32, M>, a: simd<u8, 4M>, b` | `simd<u32, M>` |
| `gather` | `p: &S T, idx: simd<u32, N>` | V |
| `load` | `p: &S W, off` (immediate) | a part P of W |
| `store` | `p: &S W, off` (immediate), `v: P` | — |
| `convert` | `a: simd<T, N>` (integer lanes) | `simd<U, N>`: each lane `cast` to the integer U (extended by T's sign, or truncated) |
| | widening: `a, off` (immediate), or `a, off, sh` (immediates) | `simd<U, M>`: lanes `off .. off + M` of a, each cast and shifted left by `sh` (below T's width) |
| | narrowing: `a, b`, `a, sh` or `a, b, sh` (`sh` immediate, 1 to U's width) | the lanes of a (then b), each shifted right by `sh`, then truncated |
| `addw` | `acc: simd<W, N>`, `x: simd<T, N>` (integers, W twice T's width), or `acc, x, off` (immediate) | `simd<W, N>`: `acc` plus x's lanes (from `off`) each cast to W |

`load` and `store` are the stage simd's own (§5.2): a part of a split
vector W at a byte offset of the reference to the whole; lowering never
makes them. Nor does it make `convert` or `addw`: the stage vectorize does (§12.2),
in its whole forms (`convert(a)`, the shifted `convert(a, 0, sh)` of a
widening and `convert(a, sh)` of a narrowing, each of U twice or half T's
width), and the stage simd makes the part forms when it splits one (a
part of the wider side from a half of a register of the narrower, two
registers of the wider side into one of the narrower; for `addw`, each
part of `acc` with the half of x that holds its lanes, `addw(acc, x,
off)`). The verifier (`verify_simd` in `src/ir.c`) requires the
operand and result types of the table. A comparison, `min` and `max`,
`shr` and `reduce_min`/`reduce_max` are signed or unsigned by T; for
float lanes they are IEEE (`min`/`max` of a NaN lane are unspecified).
The passes treat the intrinsic as they treat every intrinsic: opt.c's
constants and ranges give its result no value, and the speed passes
(src/opt_speed.c) neither move nor reorder it.

### 4.3 Calls

Lowering passes a `simd` or `mask` value in a register like any scalar.
The stage simd (§5) gives every function whose parameter or result is a
vector type that the program's baseline set (§5.1) holds in no register
the memory convention of an aggregate (docs/ir.md §2 Calls): the
parameter becomes `byval` (the callee loads it from the address at its
entry) and the result goes through a new `sret` parameter (register 0,
the others renumbered); every call of it stores the argument to a slot
and passes the slot's address, and loads the result from the slot `sret`
names (the verifier takes such a call's result, the callee's `ret` still the
vector, as written in place: `test/simd/ret_memory.mt`). The rule is decided by the baseline, never by a function's own
features, so that a `#[dispatch]` function's bodies (§8) and its
dispatcher share one signature. A vector the baseline holds travels in
a vector register (AArch64's v0–v7 and x86-64's xmm0–xmm7, as C passes a
`uint8x16_t` or an `__m128i`).

### 4.4 Lowering

Lowering makes the operators of §3.1 the intrinsic (a lane operand a
`splat` first, a shift count a `u32` after its `check_shift`),
`V.load(s, i)` the checks of §3.2, an `elem` of the slice or array at
`i`, a `cast` of it to `&S V` and a `load`; `v.store(s, i)` the same with
a `store`; `V.from(a)` the array's address `cast` and a `load`;
`v.to_array()` a `store` into the destination; `gather` the check, the
`elem 0` and the intrinsic.

## 5. The stage `simd` (`pass_simd`, `src/simd.c`)

The last IR stage (after `inline`; `mote ir --after simd`), which every
backend's IR has passed. It rewrites, per function, every SIMD register
and instruction into what the function's instruction set has. It changes
nothing in a program without vectors.

### 5.1 Instruction sets and features

A function's instruction set is the target's and its features: the
target's baseline, the features `cpu.require` and `[cpu] require` add
for the whole program (§9), and for a `#[dispatch]` body the feature it
is compiled for (§8, `ir_func.feats`). The feature names, a bit each in
the order below (the bits `__mote_cpu` gives, §9.2):

| arch | feature (bit) | lowering table | how the runtime asks |
|---|---|---|---|
| x86-64 | `sse2` (0, baseline) | SSE2: 128-bit registers | — |
| x86-64 | `sse42` (1) | SSE2 + SSSE3, SSE4.1, SSE4.2 | `cpuid` 1: ecx bits 9, 19 and 20 |
| x86-64 | `avx2` (2) | `sse42` + AVX2: 256-bit registers | `cpuid` 7: ebx bit 5, with `cpuid` 1 ecx bit 27 (OSXSAVE) and `xgetbv` 0 bits 1, 2 |
| AArch64 | `neon` (0, baseline) | NEON: 64- and 128-bit registers | — |
| AArch64 | `dotprod` (1) | `neon` + `udot` (`dot_add`) | Linux: HWCAP bit 20 (ASIMDDP); macOS: `hw.optional.arm.FEAT_DotProd` |
| AArch64 | `crc32` (2) | `neon` | HWCAP bit 7; `hw.optional.armv8_crc32` |
| AArch64 | `aes` (3) | `neon` | HWCAP bit 3; `hw.optional.arm.FEAT_AES` |
| AArch64 | `sha2` (4) | `neon` | HWCAP bit 6; `hw.optional.arm.FEAT_SHA256` |

A part has no table: every SIMD shape falls back to scalar code there
(§5.3). A feature implies the ones above it of its arch for the table
(`avx2` has SSE4.2's instructions).

### 5.2 Native shapes and the split

For a vector type V = `simd<T, N>` of W = N × size(T) bytes, the set's
part width P is the widest of its register widths (NEON 16 and 8, SSE 16,
AVX2 32 and 16) that is at most W. If there is one, V is native when W =
P and split into W / P parts of `simd<T, N × P / W>` otherwise: every
register of V becomes that many registers, every instruction one per part
written straight into the part's register (a `simd<f32, 8>` add is two
NEON `fadd .4s`); a `splat`, whose parts are all the same, is one splat
into the first part and copies of it into the others, which the speed
passes' copy propagation makes one register (task 87: the FIR filter's
tap was four `dup`s). Operations that cross parts combine them: a reduction
and `any`/`all` first combine the parts lane-wise with the elementwise
operation they reduce with (`add`, `min`, …; `or` for `any`, `and` for
`all`), `sum` and `count` add the parts' results; a `shuffle` whose
output parts each come from one input part shuffles part by part, any
other falls back (§5.3); `lane` and `with_lane` address the part that
holds the lane. A `load` or `store` of a split vector is one `simd.load`
or `simd.store` per part at its byte offset, which the backends make one
instruction with that offset (`ldr q, [x, #16]`, `movdqu xmm, [r + 16]`);
on a host a native vector's `load` or `store` (ram, or the mapped memory of
a host view such as std.gpu's buffers, docs/gpu.md §11, through a register) is
a `simd.load` or `simd.store` of the whole at offset 0 too, so that every
vector access takes the backends' folds of its address (§6, §7). An
array of vectors filled with one (`[v; N]`) stores the vector register
N times (`str q`, `movdqu`), a loop past eight (`test/simd/kernel.mt`'s
`filled`).

### 5.3 The scalar fallback

When the set has no register for V (a part, or a 64-bit shape on x86-64)
every register of V becomes N registers of T (a mask's lanes are
unsigned integers of T's width, all ones or zero) and every instruction
one scalar operation per lane: an `add` of `simd<q<8,8>, 4>` on the RP2350
is four 16-bit `add`s. A comparison is the scalar comparison, `cast` to
the lane's unsigned integer and `mul` by all ones; `select`, `min` and
`max` a comparison and a branch per lane; `not` an `xor` with all ones;
a reduction a chain of the scalar operation; `sum` a chain of adds of
the lanes `cast` to 64 bits; `any`/`all` an `or`/`and` chain and `ne 0`;
`count` the lanes' low bits added; `shuffle`, `lane` and `with_lane`
copies; `load` and `store` one scalar access per lane (`elem` of the
reference `cast` to `[T; N]`); `gather` an address per lane from the
index. Shifts take the count the same for every lane.

When V is native (or split) but the table lacks the operation (x86-64
has no `count`, no unsigned comparison, no byte shift; no set has a
64-bit integer `mul`; NEON has `dot_add` only with `dotprod` and no
`gather`), that one instruction falls back alone: its vector operands
are stored to a slot, each lane computed as above from loads of the
slot, and a vector result stored lane by lane to a second slot and
loaded from it.

### 5.4 The tables

What each set lowers to one instruction or a short fixed sequence; an
operation or lane type the table does not name falls back:

| OP | NEON (`.8b`…`.2d`) | SSE2 (XMM) | SSE4.2 adds | AVX2 (YMM) |
|---|---|---|---|---|
| `splat` | `dup`, `movi` | `movd`/`movq` + `punpckl*`, `pshufd` | | `vpbroadcast*`, `vbroadcasts*` |
| `add` `sub` | `add`/`sub`, `fadd`/`fsub` | `padd*`/`psub*`, `addps`… | | `vpadd*`/`vpsub*`, `vaddps`… |
| `mul` | 8–32-bit `mul`, `fmul` | 16-bit `pmullw`, `mulps`/`mulpd` | 32-bit `pmulld` | `vpmullw`, `vpmulld`, `vmulps`… |
| `div` | `fdiv` | `divps`/`divpd` | | `vdivps`/`vdivpd` |
| `and` `or` `xor` `not` | `and` `orr` `eor` `not` | `pand` `por` `pxor` (`not`: with all ones) | | `vpand` `vpor` `vpxor` |
| `neg` | `neg`, `fneg` | 0 − a; floats: the sign bits flipped | | 0 − a (integers) |
| `shl` `shr` | `shl`/`ushr`/`sshr` (imm), `ushl`/`sshl` by a `dup` of the count | 16–64-bit `psll*`/`psrl*`, 16/32-bit `psra*`, by an immediate or an XMM count | | — |
| compare integers | `cmeq`, `cmgt`/`cmhi`, `cmge`/`cmhs` (`ne`: `not`) | signed 8–32-bit `pcmpeq*`, `pcmpgt*` (`lt`, `ge` swapped; `ne`, `le`, `ge` inverted) | 64-bit | signed 8–64-bit `vpcmpeq*`, `vpcmpgt*` |
| compare floats | `fcmeq`, `fcmgt`, `fcmge` | f32 `cmpps` | | — |
| `min` `max` | 8–32-bit `smin`…, `fmin`/`fmax` | `pminub`/`pmaxub`, `pminsw`/`pmaxsw`, `minps`/`minpd`… | `pminsb`, `pminuw`, `pminsd`, `pminud`… | 8–32-bit `vpmin*`/`vpmax*`, `vminps`… |
| `select` | `bsl` | `b ^ ((a ^ b) & m)` | | the same with VEX |
| `bits` | a move | a move | | a move |
| `lane`, `with_lane` | `umov`/`smov`, `ins`, `dup` of a float lane | — | | — |
| `shuffle` | `tbl` with an index table in .rodata | 32-bit lanes: `pshufd` | | — |
| `reduce_add` | `addv`, `addp` (`.2s`, `.2d`), `faddp` | — | | — |
| `reduce_min`/`max` | `uminv`… (not `.2s`, `.2d`, floats) | — | | — |
| `sum` | `uaddlv`/`saddlv`, `addp` (`.2d`) | u8: `psadbw`, `pshufd`, `paddq` | | u8: `vpsadbw`, `vextracti128` |
| `any` `all` | `umaxv`/`uminv` of the bytes | `pmovmskb` | | `vpmovmskb` |
| `count` | `ushr` to one bit, `addv`/`addp` | — | | — |
| `dot_add` | `udot` (`dotprod`) | — | | — |
| `gather` | — | — | | — |
| `load` `store` | `ldr`/`str` `q` or `d`; two halves of one vector `ldp`/`stp` | `movdqu` | | `vmovdqu` |
| `addw` | `uaddw`/`saddw` (`uaddw2`/`saddw2` for the high half) | the widening of `convert` into xmm15, then `padd*` | | (falls back) |
| `convert` | widening `ushll`/`sshll` `#sh` (`ushll2`, `sshll2` for the high half); narrowing `xtn`, two `uzp1`, shifted `shrn`/`shrn2` | widening `punpckl*`/`punpckh*` with zero, with itself and `psraw`/`psrad` (signed 8 and 16 bits) or with `pcmpgtd`'s sign mask (signed 32), then `psll*` by `sh`; narrowing two: `psrl*` by `sh`, then `psllw`/`psrlw` and `packuswb`, `pslld`/`psrad` and `packssdw`, or `shufps` (64 to 32) | | (falls back) |

The authoritative table is `has()` in `src/simd.c`; the backends
implement every entry it claims (`a64_gen_simd` in `src/a64_simd.c`,
`x64_gen_simd` in `src/x64_simd.c`). A 128-bit part in an AVX2 body
takes the SSE4.2 column.

### 5.5 What `mote size --why` says

The stage records every split and fallback, a line each per function;
`mote size --why FN` prints those of FN, of its `#[dispatch]` bodies
(`FN[avx2]` …) and of the functions the inliner copied FN into, after its
chain (docs/passes.md §7), and `mote ir -v` prints all of them:

```
simd: count[avx2]: count of mask<u8, 32> falls back to scalar code (AVX2 has no count of mask<u8, 32>)
simd: count[avx2]: 1 vector operation in scalar code: 96 scalar operations
simd: count[sse2]: simd<u8, 32> is 2 x simd<u8, 16> (SSE's registers are 16 bytes)
simd: main: simd<q<8,8>, 4> falls back to scalar code (the part has no SIMD table): a register and an operation per lane
```

(`test/simd/why_x86.mt`, `test/simd/why_rp2350.mt`.)

## 6. NEON (AArch64)

A native vector is the register class `A64C_V128`: one of v0–v28, the
whole 128 bits (a 64-bit shape uses the low half and the `.8b`/`.4h`/`.2s`
arrangements). The allocator's FP pool holds it; since AAPCS64 preserves
only the low 64 bits of v8–v15 across a call, a vector interval that
crosses a call is spilled (16-byte slots). v29 joins v30 and v31 as a
scratch register (`A64_FSCR2`) for the three-vector sequences (`bsl`,
`udot` with spilled operands). Copies are `mov v.16b`, spills `ldr`/`str
q`. Loads and stores of a vector through a reference are `ldr`/`str` `q`
(`d` for 64 bits), which take any alignment; the stage simd's `load` (or
`store`) of one part followed by the next part's, 16 bytes on from the
same reference, is one `ldp` (`stp`) of the two (`pair_of`), and a part's
reference that is a chain of `cast`s and an `add` of an immediate earlier
in its block, back to a register nothing writes between and the block
reads again later, is read through that register, the immediate in the
offset (`part_base`: the stage vectorize's pointers, §12.2, need no
move; an offset no `ldr`/`ldp` scales is `ldur`); an address computation
every reader of which is such an access is not selected at all
(`a64_simd_prepare`, the selector's `skip_pos`); a pair at offset 0 from such a register, which the block later
steps by `add r, r, 32` with no read or write of it between, post-indexes
it (`ldp q0, q1, [x], #32`, `post_add`) and that add is not selected (the
selector's `skip_at`, at most `A64_MAX_SKIP`, 16, pending). A splat of a byte immediate is one `movi`. A float splat every
reader of which is a float `mul` of the same type (`lane0_of`) is a copy
of the scalar's register and its readers `fmul` by its lane 0 (`fmul
v.4s, v.4s, v.s[0]`): the FIR filter's taps (§11, docs/host.md §20) need
no `dup`. `convert` is §5.4's row. The selection is `a64_gen_simd` in
`src/a64_simd.c`; the encodings the backend adds (`uaddlv`, `saddlv`,
`udot`; for the stage vectorize `ushll`/`sshll` with their shift, `xtn`,
`shrn`, `uaddw`/`saddw` and `fmul` by element) are rows of
`test/a64/forms.objdump`, their words as LLVM's assembler makes them
(appended after the padding row; `test/a64/objdump.sh` assembles with
`-mattr=+dotprod`, which Homebrew's LLVM needs for `udot`).

## 7. SSE2, SSE4.2 and AVX2 (x86-64)

A vector is an XMM register (16 bytes) or, in an AVX2 body, a YMM one
(32): `x64_is_fp` puts both in the allocator's XMM pool. System V
preserves no XMM register, so an interval across a call is spilled; a
vector's spill slot is 32 bytes. Moves, loads and stores are `movaps`/
`movdqu` (`vmovdqu` for 256 bits), unaligned. A function with a YMM
register runs `vzeroupper` before each call and in its epilogue, and
every SSE instruction it has, scalar or vector, is the instruction's
VEX.128 form (`x64_vex_of`, applied at encoding in `src/x64_out.c`: the
destination as VEX.vvvv for the forms whose legacy encoding is `dst = dst
op src`, unused for moves, compares and conversions to a GPR, the shifted
register for a shift by an immediate; an instruction it does not know
stays as it is): a legacy SSE instruction while a register's upper half
is dirty costs Intel's cores a transition (the FIR filter's AVX2 body ran
41 times slower than its SSE2 body, and 173 times C's, before it; task
87). `x64_disasm` prints the VEX.128 forms of the SSE table. A part's
access through a `cast` (or an add of an immediate) of a register that
nothing writes between and its block reads again later uses that
register, the immediate in the displacement (`part_base`, as on AArch64,
§6), and an address computation every reader of which is such an access
is not selected (`x64_simd_prepare`, the selector's `skip_blk`). In a
function with YMM registers (all of whose SSE instructions are VEX, whose
memory operands need no alignment) a vector load read once, by a lane
operation (`add`, `sub`, `mul`, `and`, `or`, `xor`, `min`, `max`; as its
second operand, or its first when the operation commutes) later in its
block with no store, call or write of its base between, and whose
displacement fits a byte, is that operation's memory operand (`vmulps
ymm, ymm, [r + 32]`; `fold_blk`) and is not selected; and a float splat
whose operand is the load just before it, of an element of a fixed array
at a 64-bit register index just before that, each read there alone, is
`vbroadcastss` (`vbroadcastsd`) from the element (the FIR filter's taps,
`h[k]`), the element's address and the load not selected. Only a function whose instruction set has AVX2 has YMM registers
(`x64_uses_ymm`): an SSE2 function keeps the 32-byte registers the stage
simd split, unused, and runs no VEX instruction. The
vector instructions are encoded at selection (`XM_RAW`, eight bytes to a
machine instruction); the selection is `x64_gen_simd` in
`src/x64_simd.c`, the encodings `test_x64_enc`'s cases, every byte of
which matches LLVM's assembler (Homebrew's LLVM 22 where the test finds
it; Apple clang's checked by hand when they were added).

The x86-64 backend passes a slice as a fat pair (docs/x64.md §3); the
x86-64 tests of §11 still read static arrays through references to them,
as they were written before it did.

## 8. `#[dispatch(f1, f2, …)]`

doc.pdf: "`#[dispatch(avx2, neon, sse2)]` compiles a body per feature set
and resolves one function pointer at first call; it is the only indirect
call in the Mote code of such a program."

- The attribute takes feature names of §5.1 (of any arch), in the order
  they are tried. A name no table knows is refused, naming the known ones:
  `unknown CPU feature 'avx512' in #[dispatch]; the features are sse2,
  sse42, avx2 (x86-64) and neon, dotprod, crc32, aes, sha2 (AArch64)`.
  The names of the target's arch are its bodies; the others are ignored
  there (one source for every host). The list must end the target's
  features with its baseline (`sse2`, `neon`): `#[dispatch] on
  linux-x86_64 needs its baseline sse2 as the last of its x86-64
  features, the body every CPU can run`.
- On a part it is refused: `#[dispatch] is for a host: a part's features
  are its manifest's, known when it is built (docs/simd.md §8)`.
- The function must be a plain one with a body: not generic, async,
  extern, an `#[isr]` or a `#[c_callback]`.
- `simd_check` (src/simd.c), after the host's manifest, makes these
  checks; `test/simd/err_dispatch_*.mt`.

Lowering (`synth_dispatcher` in src/ir_lower.c) makes one IR function per
body, `count[avx2]`, `count[sse2]`, each the whole function lowered from
the same source with that feature (`ir_func.feats`, flag
`IRF_DISPATCH`), and the function callers call, `count`, the dispatcher,
of the same signature:

```
  %2: usize = load.ram @count.fn          ; static var, 0 until resolved
  %3: bool = eq %2, 0
  cbr %3, bb1, bb4
bb1:
  %4: u64 = intrinsic cpu()               ; the feature bits of §5.1
  %5: u64 = and %4, 4                     ; avx2
  %6: bool = ne %5, 0
  cbr %6, bb2, bb3
bb2:
  %7: *u8 = fnaddr @count[avx2]
  %8: usize = cast %7
  store.ram @count.fn, %8
  br bb4
bb3:                                      ; the baseline's, unconditional
  …
bb4:
  %14: usize = load.ram @count.fn
  %15: u64 = intrinsic call_ptr(%14, %0)
  ret %15
```

(`test/ir/simd.mt`.) `call_ptr` is the only indirect call the IR has: its
callee field names a body for the signature (all are the same), its
operands are the pointer and the arguments, `sret` as a call's; the
AArch64 backend makes it `blr x17`, the x86-64 one `call r10`. Two calls
racing to resolve store the same pointer. `fnaddr` may name an
`IRF_DISPATCH` body; that reference keeps the bodies (pass_reach, the
inliner's clean-up), pass_mconst enters them as it enters an entry point
(their parameters are anything), pass_mono never merges two functions of
different features, and no call of one exists to inline. The dispatcher
is an ordinary function and may be inlined. `mote size --unsafe` (on a
host too) lists every `call_ptr` under `indirect calls:` with the
function it is in and the bodies it may reach, the program's only
indirect calls in Mote code, beside the callbacks handed to C
(docs/cabi.md §8).

## 9. `std.cpu`: `require` and `has`; `[cpu] require`

```
use std.cpu
comptime cpu.require(avx2)          // the build assumes the machine
if cpu.has(dotprod) { … }            // per #[dispatch] body
```

- The argument is a feature named bare: one of std.cpu's constants, which
  the resolver looks up in std.cpu for a call of `cpu.require` or
  `cpu.has` (`cpu_call` in src/resolve.c); anything else is refused:
  `cpu.require takes a CPU feature named bare, as in cpu.require(avx2)`.
- `cpu.require(F)` is a build fact, written `comptime cpu.require(F)`:
  the checker records it, `simd_check` adds F's bit to the program's
  features (`program.cpu_feats`) with `[cpu] require` of mote.toml's
  (docs/host.md §5, which now knows `sse2` and `dotprod` too); every
  function is compiled with them (§5.1), and `_start` calls `__mote_cpu`
  before anything else and, when one is missing, writes `mote: this
  program needs the CPU feature avx2 (cpu.require), which this machine
  lacks` to stderr and exits with status 126. A feature of another arch
  is refused: `cpu.require(neon): linux-x86_64 is x86-64; neon is an
  AArch64 feature`; on a part: `cpu.require is for a host`. The comptime
  interpreter evaluates it to `()`.
- `cpu.has(F)` is a `bool` known when the function is lowered: true when
  F is of the target's arch and in the function's instruction set (§5.1).
  In a `#[dispatch]` body it is the body's feature. It is not comptime:
  the comptime interpreter refuses it, since one source is lowered once
  per body.

### 9.2 The runtime's feature query (`__mote_cpu`)

The intrinsic `cpu()` (`%m: u64 = intrinsic cpu()`) calls the runtime's
`__mote_cpu`, which gives the bits of §5.1 (the baseline always set):

- x86-64 (`src/x64_rt.c`): `cpuid` and `xgetbv` as §5.1's table says
  (rbx saved).
- AArch64 Linux (`src/a64_rt.c`): `_start`, when the program asks, walks
  past argv and envp to the auxiliary vector and keeps `AT_HWCAP` (16);
  `__mote_cpu` maps its bits.
- AArch64 macOS: `sysctlbyname` of libSystem for each feature's name, a
  feature set when the call succeeds with a non-zero value.

## 10. `f64`

`f64` is a scalar of the IR on a target whose capabilities say `fpu64`:
the hosts (each host manifest's `CAPS.fpu64`), which lower it to the
AArch64 `d` registers and SSE2's `sd` instructions (docs/host.md §7,
docs/x64.md §5). Its arithmetic, comparisons, literals, constants and
casts are those of `f32` (docs/ir.md §2.6) in 64 bits. On a part no
manifest says `fpu64` and there is no software floating point
(`softfloat64` is a capability no part has yet), so `f64` is refused
wherever it appears, naming the capability: `f64 (it needs the
capability fpu64, which no part has, and there is no software floating
point) is not supported by the Phase 1 IR` (`test/thumb/v8m/f64.mt`); a
package states `requires = ["fpu64"]` (docs/deps.md) to be refused by
name before it is compiled. `simd<f64, N>` follows: native on NEON
(`.2d`) and SSE2 (`pd`), refused on a part as its lanes are.

## 11. The SIMD line counter and the measurements

`bench/simd/count_lines.mt` counts the newlines of its standard input,
read a mebibyte at a time, with `#[dispatch(avx2, sse42, sse2, dotprod,
neon)]` over `simd<u8, 64>` steps (four NEON or SSE registers, two AVX2
ones) and prints the count; the `dotprod` body sums the matches with
`udot`, the others subtract each match's 0xff from byte counters and add
them up every 255 steps. `bench/simd/count_lines.c` is the hand-written C
version with NEON intrinsics (AVX2 ones on x86-64). `bench/simd/run.sh`
builds both, checks the counts against `wc -l`, times them (the best of
several runs, `bench/simd/wall.c`) on a 1 GiB file, and with `UPDATE=1`
writes `bench/simd/results.md`, the record of the Done line: the images'
sizes (the x86-64 static ELF with its three bodies, the AArch64 ELF and
Mach-O with two), the AArch64 times against clang -O2, and the x86-64
timing, deferred to an x86-64 machine (`sh bench/simd/run.sh MOTE . x86`
there; a time taken under emulation means nothing).

`test/simd/fallback_rp2350.mt` is the Done line's scalar fallback test:
a `simd<q<8,8>, 4>` kernel (and byte vectors) built for the RP2350 and
run on its simulator against values worked out by hand.
`test/simd/run.sh` is the suite's: `test/simd/lanes.mt` natively on an
AArch64 host (it is also an RP2350 golden, every operation there the
scalar fallback), `test/simd/kernel.mt` (the line counter's kernel against a
plain loop at every length from 0 to 300 and every offset below 64)
natively, the x86-64 line counter's size and its three bodies'
instructions in its listing, and with `MOTE_CONTAINER_AMD64`
`test/simd/x86_smoke.mt` as an x86-64 image three times, once with each
body first.

## 12. The stage `vectorize` (`pass_vectorize`, `src/vectorize.c`)

Between `inline` and `simd` (`mote ir --after vectorize`; `mote ir -v`
says what it did to each loop, a line each). It runs on a host at
`opt = "speed"` only (`program.opt`, a host manifest), and does nothing
and says nothing elsewhere: a part's code is what it was. It makes no
instruction the stage simd and both backends do not already lower, but
`simd.convert` (§4.2), which they lower per §5.4. Every function is looked
at in its own instruction set (§5.1: a `#[dispatch]` body in its
feature's).

### 12.1 The loops it takes, and the guard

A *counted loop* is a header block of a comparison and the `cbr` on it,
`E < B` or `E <= B` (`E` the induction register `iv`, or `iv + c` with an
immediate `c`, an add the header computes), `B` an immediate or a register
the loop does not write, `iv` an unsigned integer, and one body block, the
header's first successor and its only predecessor, ending in a `br` to the
header, which writes `iv` once, `iv = add iv, s` (an immediate `s` from 1
to 4096), and reads `iv` only before. A body with a call, a `set_len`, a
`memcpy`, a `fill`, a `field_rmw`, an async instruction or an intrinsic
other than `simd` is not taken. Of more than `VEC_MAX_BODY` (256)
instructions neither. Nor is a loop of a constant count of at most
`VEC_UNROLLED_TRIPS` (16) versioned, nor taken in lanes below
`VEC_SMALL_LANES` (8) trips: `B` an immediate and `iv` set by `copy` of
an immediate last in the one block that enters the header (`-v`: `the
loop at bbN left alone: a constant count of N, …`); the backend copies
it out (docs/host.md §17, `pass_unroll`), where a vector loop would be a
guard that a count below the lanes fails and a versioned copy a loop
that keeps it from being copied out. A count of 8 to 16 that goes in
lanes does (two vectors of u32 beat sixteen scalar copies).

Each register the body reads is *invariant* (not written in the loop, an
immediate, or written once in the body by a pure operation that cannot
trap of invariants, before every read: copy, arithmetic but division,
shifts, comparisons, casts, an address, `len`), an *index* (`iv`, and a
register written once by `add` of an index and an invariant, `sub` of an
invariant from an index, or an integer `cast` or `copy` of an index: `iv`
plus an invariant, in some integer type, with coefficient 1), an
*element's address* (`elem A, i` of an invariant array or slice `A` at an
index `i`) or *varying* (anything else, including a register carried from
one iteration to the next).

A check the guard proves (*removable*): `check_lt i, n` or `check_le i, n`
of an index `i` and an invariant `n`; an unsigned `check_add` of an index
and an invariant; and any `check_lt`, `check_le` or unsigned `check_add` of
invariants alone, which has the same outcome on every iteration.

The *guard* is a block on every edge into the header from outside the
loop. It runs the original loop (the header as it was) unless all of these
hold, each a comparison and a `cbr` to the original loop:

- the body runs at least once from `iv0` (`iv` on entry), and a bound
  `ivmax` of the iv values it runs with has no wrap of `iv + c` in reach:
  `B >= c + 1` (for `<`), `B <= max - s + 1` (for `<`; `max - s` for
  `<=`), `ivmax = B - c - 1` (`B - c`), `iv0 <= ivmax`. (The vector loop
  of §12.2 instead counts exactly, `ivmax` the last iv it runs.)
- every index a removable check or an element's address reads, computed
  at `iv0` and at `ivmax` from copies of the body's instructions
  (`clone_at`, at most `VEC_MAX_DEPTH`, 32, links deep), has
  `index(ivmax) - index(iv0) == ivmax - iv0` in the index's own type (and
  `ivmax - iv0` fits that type): the index does not wrap between, so it is
  monotonic, and consecutive iterations' indices are consecutive; for an
  index that is `iv` plus or minus registers not written in the loop and
  immediates, through copies, adds and subs in iv's own type alone, the
  difference is `ivmax - iv0` in that type's wrapping arithmetic whatever
  the values, so that test is not made (round 3 of task 87: the
  convolution's nine indices a row);
- every removable check holds at `ivmax` (for a `check_add`, `a <= max -
  b`), hence at every iteration (monotonic);
- every store's elements (for an element's address: `elem` at the index
  at `iv0` and at `ivmax`, as addresses) do not overlap the elements of
  another array the loop accesses (§12.2; two accesses of the same array
  register must have the same index register, or the loop is not
  vectorized).

So the new loop runs only where no check it leaves out could fail, and the
original loop, when it runs, traps where it would have. A guard's
comparison that holds whatever runs — a register against itself (`eq`,
`le`, `ge`) or two non-negative constants that hold (a bound of 32
against 1) — is no test (round 2 of task 87: the FIR filter's tap loop
tested `32 >= 1` at every outer iteration).

### 12.2 In lanes

A counted loop of step 1 and condition `iv < B` becomes SIMD code when
every instruction of its body is one of:

- an invariant's, an index's or an element's address computation, or a
  removable check: left as it is (scalar);
- a `load` or `store` (ram) at an element's address, of an integer or float
  `T`: a `simd<T, VF>` load or store of the VF consecutive elements;
- `add`, `sub`, `mul` (integers: `mul` by 2^k is `shl`), `and`, `or`,
  `xor`, `div` (floats), `shl` and `shr` by an immediate below the width,
  `neg`, `not`, `copy` of varying values and invariants (an invariant's
  operand a splat made before the loop), each in the instruction set's
  registers (`simd_lowers`: native or split, never scalar code);
- an integer `cast`: `simd.convert`, a width step at a time (unsigned to
  an intermediate width; a signed source more than a step away is not
  converted); a widening cast read only by a `mul` by 2^k or `shl` by k
  below the narrow width is one `convert(a, 0, k)`, a narrowing cast of a
  `shr` by k (1 to the narrow width) read only there one `convert(a, k)`,
  and a widening cast by one step read only by an `add` (a sum's too) is
  in that add, `addw(acc, a)`;
- a *sum*: `acc = add acc, v` of an integer register written there alone,
  read there and by a `check_add acc, v` before it alone, `v` varying of
  its type. It becomes a vector of partial sums (zero before the loop),
  added up after (`reduce_add`) into `acc`. Its `check_add` goes when the
  guard proves the bound below: `v` is a `cast` of an integer `S`
  narrower than `acc`'s `A`, so each addend lies in `[min S, max S]`; with
  `m` the elements the vector loop adds, the guard requires `m <= max A /
  max(|min S|, max S)`, `acc <= max A - m * max S` and (signed) `acc >=
  min A + m * |min S|`. Then no prefix of the sum overflows in any order,
  the lanes' wrapping adds give the exact sum, and the original loop adds
  the rest with its checks. Float sums are not taken (their order would
  change).

and nothing of the body but `iv` and the sums is read after the loop.
VF is the widest register (§5.1: 16 bytes; 32 in an AVX2 body) over the
narrowest lane, times 2 when the widest lanes still make at most 64 bytes:
`blur`'s `u8` stencil widened to `u16` runs 32 pixels a step on NEON and
SSE2, as two `u8` and four `u16` registers. The guard (§12.1) also needs
`m = (B - iv0) & -VF > 0`; the vector loop runs `iv` from `iv0` to
`iv0 + m` by VF, the body's invariants computed once before it (copies,
which its copies of the indices read), each element's address a register
of its own (made at `iv0` before the loop, stepped by VF elements: the
guard proved the indices consecutive) when there are at most
`VEC_PTRS_A64` (12) of them on AArch64 and `VEC_PTRS_X64` (4) on x86-64
(the registers they leave the loop's values); else, when the accesses
form at most that many groups (one array, each index `root + c` through
casts to as wide an unsigned integer and adds and subtractions of
immediates from one index `root`, and each group has fewer pointers than
accesses), one pointer per group, made at its smallest `c`, its accesses
at their distance from it, and the guard also requires that `root` does
not wrap and that each index at `iv0` is `root` zero-extended plus `c`
(`split_index`: blur's nine reads, one row each `y * W + x` plus a
constant, are one group, and its store another); else every access keeps
its index. Then the sums are added into their registers and the original
loop, unchanged, does the remaining fewer than VF iterations from where
the vector loop stopped.

### 12.3 Versioned

A counted loop not taken in lanes, with a removable check or a guarded
sum, gets a copy without its removable checks and its sums' checks (and
the pure instructions only they read), which the guard enters; the
original loop is the other branch. A *guarded sum* is docs/host.md §17's
(step 5): `check_add acc, v : T` right before `acc = add acc, v` (or
`sub`), acc written in the loop there alone, T signed or of at most 32
bits, v within [vlo, vhi] there by docs/passes.md §5's analysis (run on
the function once for the loop, only when it has such a check), each
bound within 2^31 (`VEC_MAX_STEP`); the guard then requires the trips,
`(ivmax - iv0) / step + 1`, below 2^31 (`VEC_MAX_TRIPS`) and, in i64,
`acc ≤ max(T) − trips × dhi` (dhi > 0) and `acc ≥ min(T) + trips × −dlo`
(dlo < 0), dlo and dhi v's bounds (negated and swapped for a `sub`). So
the loop is versioned once, here, with both kinds of check: pass_version,
which runs later in the backend, finds nothing left in the copy to guard
(`test/opt/speed/version.mt`; until round 2 of task 87's speed work it
found the copy entered by a `cbr` it does not take, and the copy kept its
sum's check). The copy's
header and temporaries (registers written once in the body, read only
after, read nowhere else) are registers of their own; its vector accesses
(an element's address every reader of which is a cast to a reference to
a vector) in groups as in §12.2, one pointer each when that takes at most
the budget and no more pointers than accesses (the indices compared by
value: the same operation of the same operands, `same_value`), so that its values
do not share an interval with the original loop's: the IR is not SSA, and
one register in both loops would keep both alive across both (the
allocators spilled everything when they did). The FIR filter's tap loop
(one check of `V.load(x, i + k)`) and the convolution's step (28: ten
bounds checks, nine overflow checks of `r + x`, the rest invariants'; its
nine loads and its store four groups: three rows and the output) are
versioned (docs/host.md §20).

### 12.4 What `mote ir -v` says, and the tests

```
vectorize: blur: the loop at bb3 in lanes of 32, 10 checks in its guard
vectorize: conv[neon]: the loop at bb3 versioned, 28 checks in its guard (not in lanes: its induction register does not step by 1 to a bound)
vectorize: main: the loop at bb35 not in lanes: an index is used as a value
vectorize: 13 counted loops: 4 in lanes, 0 versioned; 6 checks proven in guards
```

`test/simd/vec/vectorize.mt` and `vectorize_x86.mt` (`mote ir -v
--after vectorize`, AArch64 and x86-64: a sum, a stencil, a versioned
loop); `test/testing/host/vec/` (natively, `test/testing/host/run.sh`):
each form against a loop the stage leaves alone at every length from 0 to
70, the sum's bound failing (the original loop adds), its overflow and a
bounds check trapping at their lines, a versioned check trapping, an index
that wraps in `u32`; the Goose ports `sum` and `blur` and the FIR and
convolution programs (their outputs, by `bench/goose/run.sh` and
`bench/host/run.sh`).
