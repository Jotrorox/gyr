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
- the SIMD line counter, its C fixture and the measurements (§11).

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

`load` and `store` are the stage simd's own (§5.2): a part of a split
vector W at a byte offset of the reference to the whole; lowering never
makes them. The verifier (`verify_simd` in `src/ir.c`) requires the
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
names. The rule is decided by the baseline, never by a function's own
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
instruction with that offset (`ldr q, [x, #16]`, `movdqu xmm, [r + 16]`).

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
| `load` `store` | `ldr`/`str` `q` or `d` | `movdqu` | | `vmovdqu` |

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
(`d` for 64 bits), which take any alignment. A splat of a byte immediate
is one `movi`. The selection is `a64_gen_simd` in `src/a64_simd.c`; the
encodings the backend adds (`uaddlv`, `saddlv`, `udot`) are rows of
`test/a64/forms.objdump`, their words as LLVM's assembler makes them
(Apple clang's, appended after the padding row).

## 7. SSE2, SSE4.2 and AVX2 (x86-64)

A vector is an XMM register (16 bytes) or, in an AVX2 body, a YMM one
(32): `x64_is_fp` puts both in the allocator's XMM pool. System V
preserves no XMM register, so an interval across a call is spilled; a
vector's spill slot is 32 bytes. Moves, loads and stores are `movaps`/
`movdqu` (`vmovdqu` for 256 bits), unaligned. A function with a YMM
register runs `vzeroupper` before each call and in its epilogue. The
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
