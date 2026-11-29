# shader — the construct, its bindings and stages, Lane Mote, the lane AST, the CPU-lanes engine

This file is the spec of the `shader` construct (Phase 4 tasks 89 and
90): the parser's part (`src/parse.c`, `parse_shader`), the type
checker's (`src/check.c` and `src/types.c`: the bindings, the `gpu`
layout's std430 rules, the stage headers and their built-in inputs, the
handle), the pass that hands each shader to the standard library and to
its engine (`src/shader.c`, `src/shader.h`), `mote check --shaders`, the
library `std/shader/` (`token.mt`, `ast.mt`, `parse.mt`, `dump.mt`: the
Lane Mote grammar, its types, the lane AST and its refusals), the engine
interface, and the first engine, CPU lanes (`std/hal/engines/cpu_lanes/`,
§12–§15; the generated code's place in the program in `src/driver.c`,
the handle's calls in `src/ir_lower.c`, `mote size --shader`). The
SPIR-V engine (task 91, `std/hal/engines/spirv/`) and the Metal engine
(task 93, `std/hal/engines/msl/`, docs/gpu.md §10) read the same lane
AST (§9); which engine a program gets is §11.1. The code follows this file; when they disagree, the code is
wrong or this file is changed first, in the same commit.

doc.pdf, "GPU shaders": "A GPU is the same idea as a PIO block, scaled
up … Mote exposes it the way it exposes PIO: one shader construct, one
body language, one handle type, and the engine (Vulkan, Metal, later
D3D12 and WebGPU) chosen from the host manifest, never by the
developer." The construct copies `program` (docs/program.md) exactly:
the compiler parses what the type checker needs (the bindings and the
stage headers), the stage bodies stay tokens until a comptime pass hands
them to `std.shader.parse`, which makes the lane AST with spans at the
user's tokens, and the engine of the host or part lowers that AST at
compile time.

## 1. A shader

doc.pdf's particle example, the reference program
(`test/shader/particles.mt`):

```
struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame    gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

shader particles {
    uniform frame: Frame
    storage ps:    [Particle]                 // read-write buffer, length from the binding

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]                        // lane-local copy
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        ps[id] = p
    }

    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        let offset = [simd(-1.0, -1.0), simd(1.0, -1.0), simd(-1.0, 1.0), simd(1.0, 1.0)][v]
        Position { clip: simd(p.pos + offset * 0.01, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }
}
```

A shader is an item (top level of a module, `pub` allowed). Its braces
hold **binding lines** and **stages**, in any order. The compiler parses
the binding lines and the stage headers (§2) and types them and the
handle (§3, §4); each stage's body stays tokens until the comptime pass
hands them to `std.shader.parse` (§5–§10).

## 2. Parsing (`src/parse.c`)

`shader NAME {`, then lines, each ended by a line break or `;`:

| line | node | slots |
|---|---|---|
| `uniform NAME: TYPE` | `SH_BIND` (op: uniform) | `type` |
| `storage NAME: [TYPE]`, `storage NAME: &[TYPE]` | `SH_BIND` (op: storage) | `type`: the array type; `&` makes it read-only |
| `texture NAME: texture<FORMAT>` | `SH_BIND` (op: texture) | `type` |
| `sampler NAME` | `SH_BIND` (op: sampler) | — |
| `push NAME: TYPE` | `SH_BIND` (op: push) | `type` |
| `compute NAME(PARAMS) workgroup N { BODY }` | `SH_STAGE` (op: compute) | params as `PARAM` nodes, `workgroup`: the INT |
| `vertex NAME(PARAMS) -> TYPE { BODY }` | `SH_STAGE` (op: vertex) | params, `ret`: the type |
| `fragment NAME(PARAMS) -> TYPE { BODY }` | `SH_STAGE` (op: fragment) | params, `ret` |

The binding words and the stage words are contextual (lex.h: they stay
identifiers). A line that starts with none of the eight words is `expected
a binding (uniform, storage, texture, sampler, push) or a stage (compute,
vertex, fragment) in shader 'NAME'`, and parsing goes on at the next line.
A parameter is `NAME: TYPE`; a stage takes 0 to 8 of them.

A stage body is every token from its `{` to the matching `}`. Its
brackets must nest, as a program body's (docs/program.md §2): a `)`, `]`
or `}` that does not close the innermost open bracket is an error naming
that bracket and its position, each open bracket counts one level against
`MAX_DEPTH`, and `'{' is never closed` at the stage's brace if the file
ends first. The SH_STAGE node keeps the body as tokens (`toks`, `ntoks`,
braces included). The SHADER node keeps the whole braced range of the
shader as tokens too (for printing) and the name's span in `aux` and `nsp`;
`mote parse --ast` prints the tokens as an opaque block does, then the
binding and stage nodes. module.c declares the shader as a `DK_SHADER`
item.

**Printing and `mote fmt`.** A shader is printed verbatim, as a program
is: `shader`, its name, and the source from its opening to its closing
brace, comments as written (`test/format/shader.mt`). The round trip
holds.

`shader` is a keyword; `use std.shader` names the library module anyway
(the parser accepts it as a segment of a `use` path, as it does
`program`).

## 3. The bindings and the stage headers (`src/check.c`, `shader_header`)

### 3.1 Bindings

- `uniform NAME: T` and `push NAME: T`: T is a struct declared with the
  `gpu` layout (`a uniform binding takes a struct with the gpu layout, as
  in struct Frame gpu { … }; 'Plain' has none`). At most one `push` line
  (`a shader has one push block, 'a' (push constants are one range)`, a
  note at the first).
- `storage NAME: [T]` (read-write) or `&[T]` (read-only): T is a `gpu`
  struct or a gpu scalar or vector (§3.2); the array has no length, which
  the binding gives at run time (`a storage binding is an array without a
  length, [Particle]: its length is the bound buffer's`).
- `texture NAME: texture<F>`: F is one of `f32x4` (four f32 channels),
  `u8x4` (four 8-bit unorm channels, read as `simd<f32, 4>` in 0..1),
  `f32` (one f32 channel), `u32` (one u32 channel)
  (`a texture's format is f32x4, u8x4, f32 or u32, not rgba`).
- `sampler NAME`: a sampler; its filter and addressing are the bound
  sampler object's.
- names are unique within the shader, stages included (the resolver's
  `duplicate definition`); at most `SHADER_MAX_BINDINGS` (16) bindings.

The **places** are the compiler's, never written by hand (doc.pdf: "Bind
slots, descriptor sets and push ranges are assigned by the compiler"):
every binding but `push` is in descriptor set 0, numbered 0, 1, 2, … in
declaration order; the push block is one push-constant range at offset 0
of its struct's size.

### 3.2 The `gpu` layout: std430 (`src/types.c`, `LAY_GPU`)

A struct declared `gpu` has the same bytes on every target and on the
GPU: its fields in declaration order at std430 offsets, whatever the
target's own alignment rules (an AVR's are byte alignment). A field of a
gpu struct is one of:

| type | size | alignment |
|---|---|---|
| `f32`, `i32`, `u32` | 4 | 4 |
| `q<I,F>` of 16 or 32 bits (the CPU-lanes engine's, §12.5) | 2, 4 | 2, 4 |
| `simd<T, 2>` of the above | 2 × size(T) | 2 × size(T) |
| `simd<T, 4>` of the above | 4 × size(T) | 4 × size(T) |
| `[T; N]` of the above or of a gpu struct | N × stride, stride = size(T) rounded up to align(T) | align(T) |
| another `gpu` struct | its size | its alignment |

The struct's alignment is its largest field's, its size the end of its
last field rounded up to that. Anything else is refused at the field:
`field 'ok' of gpu struct 'Frame' has type bool, which a GPU buffer does
not hold (use u32)`; `simd<f32, 3>` cannot be written (a `simd`'s lanes
are a power of two, docs/simd.md §2.1), so vec3 has no place in a
binding — the std430 vec3 padding trap is not there to fall into. A
`[simd<f32, M>; N]` (N and M 2 to 4) is what Lane Mote reads as
`mat<f32, N, M>` (§7.1): N columns of M rows, the column stride the
vector's size, as std430 lays a matrix out.

`mote check --layout` prints a gpu struct's offsets as it prints any
struct's, with `gpu (std430)` on its line (`test/shader/layout.mt`).

### 3.3 Stage headers

- `compute NAME(PARAMS) workgroup N`: N is 1 to 1024 invocations
  (`a workgroup has 1 to 1024 invocations, not 0`); one dimension.
- `vertex NAME(PARAMS) -> Position`: the result is the built-in output
  `Position` (`a vertex stage returns Position: its clip position and its
  @varyings`).
- `fragment NAME(PARAMS) -> simd<f32, 4>`: the colour written to the
  target (`a fragment stage returns simd<f32, 4>, the colour`).

Parameters are **typed built-in inputs**, by name (doc.pdf: "Stage inputs
(id, v, pixel, workgroup_id) are typed built-ins, not magic variables"):

| stage | name | type | meaning |
|---|---|---|---|
| compute | `id` | `u32` | the invocation's index in the dispatch (global x) |
| compute | `local_id` | `u32` | its index in its workgroup |
| compute | `workgroup_id` | `u32` | its workgroup's index |
| vertex | `id` | `u32` | the instance index |
| vertex | `v` | `u32` | the vertex index within the instance |
| fragment | `pixel` | `simd<f32, 4>` | the fragment's window coordinates |
| fragment | any other name | `f32`, `i32`, `u32`, `simd<f32\|i32\|u32, 2..4>` | a varying (§3.4) |

A built-in written with another type is `stage input 'id' of a compute
stage is u32, not i32`; a name that is no built-in of that stage is
`'pixel' is not an input of a compute stage; its inputs are id, local_id,
workgroup_id`. The types are checked by their spelling (the vocabulary of
Lane Mote, §7.1), not by Mote's type checker: a stage's parameter
`simd<f32, 3>` is a Lane Mote vector.

### 3.4 The varying contract

A vertex stage's result is `Position { clip: …, @name: … }`: `clip`, a
`simd<f32, 4>`, and any number of **varyings**, `@`-named fields (doc.pdf:
"A vertex stage returns a struct whose fields are the clip position and
@-named varyings; the matching fragment stage takes those varyings by
name, and a mismatch is a type error"). The varyings are in the vertex
body, so `std.shader.parse` finds them (§8.6); each name has one type in
the whole shader, and the shader's varyings, in order of first
appearance, are numbered: that number is the varying's **location** on
every engine.

A fragment stage's non-built-in parameters are varyings by name. The
pairing is the draw call's, `sh.draw(corner, shade, …)` (§4): after the
lane parse, `src/shader.c` checks that every varying the fragment stage
takes is one the vertex stage writes, with the same type: `fragment stage
'shade' takes varying 'colour', which vertex stage 'corner' does not
write; it writes 'color'`; `fragment stage 'shade' takes varying 'color'
as simd<f32, 3>; vertex stage 'corner' writes it as simd<f32, 4>`, each at
the fragment's parameter, with a note at the vertex's `@field`
(`test/shader/err_varying_name.mt`, `err_varying_type.mt`).

## 4. The handle (`src/check.c`)

A shader's name is a value of type `shader NAME` (TY_OPAQUE, decl the
shader, `SH_DECL`). The handle `Shader<NAME, Loaded>` is written as it
prints, so a struct can keep one and a function take one. Its methods
are the same on every engine (doc.pdf: "One handle, every engine"):

| receiver | method | type |
|---|---|---|
| `shader S` | `load()`, `load(dev)` | `Shader<S, Loaded>` |
| `Shader<S, Loaded>` | `bind(B = &value, …)` | `()` |
| | `dispatch(STAGE, groups = N)` | `()` |
| | `draw(VERTEX, FRAGMENT, instances = N, vertices = N, …)` | `()` |
| | `submit()` | `()` |
| | `readback(&buffer)` | `Future<()>` |

- `load(dev)`: dev is a reference to the device the engine runs on (on a
  GPU engine std.gpu's, task 91); the CPU-lanes engine needs none and
  takes `load()` as well.
- `bind`: named arguments, each a binding of the shader, each a reference.
  A `uniform` or `push` binding takes `&T` of exactly its struct
  (`binding 'frame' of shader 'particles' takes &Frame, not &Particle` —
  doc.pdf: "binding a struct of the wrong type … is a compile error"; the
  value is copied at the bind, as a GPU engine copies it into a mapped
  buffer); a `storage` binding `&mut [T]`, `&mut [T; N]` (read-only:
  `&[T]` too) of exactly its element type, or a reference to a struct
  named `Buffer` whose first type argument is T (std.gpu's buffer); a
  texture a reference to a struct named `Texture`, a sampler one named
  `Sampler`. `shader 'particles' has no binding 'f'; its bindings are
  'frame', 'ps'`; a binding given twice in one call is an error.
- `dispatch(STAGE, groups = N)`: STAGE names a compute stage of the
  shader (a bare name, looked up among the shader's stages, never in the
  scope around the call: `shader 'particles' has no stage 'stp'; its
  stages are 'step', 'corner', 'shade'`; `'corner' is a vertex stage:
  dispatch runs a compute stage`); `groups` is a `u32`, the number of
  workgroups: the dispatch runs `groups × workgroup` invocations, `id`
  0 to that less one.
- `draw(V, F, instances = N, vertices = M, topology = T, blend = B, depth =
  D)`: V a vertex stage, F a fragment stage, `instances` and `vertices`
  `u32`, `topology` one of the names `TriangleList`, `TriangleStrip`,
  `LineList`, `LineStrip`, `PointList` (default `TriangleList`; a point
  is a pixel), `blend` and `depth` `bool` (default `false`): alpha
  blending, and the depth test (less) and write against the target's
  depth, cleared to 1 with the target. A draw goes to the device's target:
  its window, or a texture `gpu.target` names (docs/gpu.md §10.8). The
  varying contract (§3.4) is checked here.
- `submit()`: what is recorded starts on the GPU now, without waiting (a
  later present, submit or readback still waits for all of it); on the
  CPU-lanes engine nothing (a dispatch has finished when it returns).
- `readback(&b)`: a future that completes when the engine's writes to b
  are visible to the CPU (on the CPU-lanes engine at once, §14).

**Bound before use.** doc.pdf: "forgetting a binding before dispatch is a
compile error, not a validation-layer message at runtime". After the lane
parse, `src/shader.c` walks each function in order and keeps, for each
handle held in a local variable, the bindings bound on every path to the
point (an `if`'s branches meet in what both bound; a loop's body starts
from what was bound before it, and after the loop only that is known;
leaving a block forgets a binding whose value was rooted in a local of
that block). A `dispatch` or `draw` whose stages use a binding not bound
on every path is `dispatch of 'step' needs binding 'ps' of shader
'particles', which is not bound on every path to here`
(`test/shader/err_unbound.mt`). A handle a function receives as a
parameter is taken as bound (the check is per function).

**Lifetimes.** Root inference (docs/roots.md) treats a `bind` call as a
store of each argument's roots into the handle (a weak update), and a
handle as a value that holds references: a handle with a local's buffer
bound cannot outlive it (S1, the escape rules), as a struct holding the
reference could not.

The IR has no code of its own for a handle: each method is a call into
the engine's code (§13 for CPU lanes).

## 5. The comptime pass (`src/shader.c`)

The driver loads `std.shader` (std/shader/) as if imported when a loaded
module has a shader block (`shader_any`), and the engine module the
shaders need (§11). At the end of `comptime_run`, after the program
bodies, `shader_bodies` takes each shader of each module in order, as one
comptime evaluation with the project's budgets:

1. **Header** — a `std.shader.Header` value: the shader's name and span;
   `fpu32`, whether the target computes in f32 (a part's CAPS.fpu32, read
   from its manifest's syntax; true on a host and with no target);
   `types` and `fields` (§9.1): every gpu struct a binding reaches, its
   fields at their std430 offsets, and their types; `bindings` (§9.2: name,
   kind, type, writable, set, slot, span); `stages` (§9.3: name, kind,
   workgroup, parameters with their built-in kind and type, result type,
   span, and the stage's token range `first`, `count` in the tokens).
2. **Tokens** — one `[Token]` of every stage's body, each stage's tokens
   from the first after its `{` to its `}`, newlines included, then one
   `End` token at the `}`. A `Token` is `kind` (`Newline`, `Ident`,
   `Keyword` — every Mote keyword, `Int`, `Float`, `Literal` — any other
   literal, `Punct`, `End`), `text` (its source text, at most
   `SHADER_TEXT_MAX` = 40 bytes: a longer name is an error naming the
   limit), `value` (an `Int`'s value; a `Float`'s nearest f32, its IEEE
   bits, `strtof` of its digits), `frac` and `scale` (a `Float`'s digits
   as an integer and the number of them after the point: `21.5` is 215
   and 1, so that a q<I,F> literal is rounded exactly, §7.2), and `sp`. At
   most `SHADER_MAX_TOKENS` (4096) tokens in one shader.
3. `std.shader.parse(&header, &tokens) -> Lanes`. Its result, the lane
   AST, is kept on the SHADER node (`node->val`), the header on the
   shader's decl (`decl->val`).
4. The varying contract at each draw call (§3.4) and the bound-before-use
   check (§4).
5. The engine's `lower` (§11).
6. With `--shaders`, `std.shader.dump(&header, &lanes, &mut text)` and the
   text printed (§6), then the engine's dump.

A shader whose parse reported an error keeps no value; the next shader is
still parsed. The types and functions the pass needs (`Header`, `Type`,
`T`, `Scalar`, `Format`, `Field`, `Struct`, `Binding`, `BindKind`,
`Stage`, `StageKind`, `Param`, `Builtin`, `Token`, `Span`, `Kind`,
`parse`, `dump`) must exist in std.shader with these names; a missing one
is an error at the shader naming it. Without one: `shader bodies are
parsed by std.shader, which no standard library loaded here has`.

## 6. `mote check --shaders`

For each shader, after every check passed, `std.shader.dump`'s text
(`test/shader/*.mt`; the particle example's):

```
shader particles @11:8
  uniform frame: Frame                       set 0 binding 0, 24 bytes, used by step (read)
  storage ps: [Particle]                     set 0 binding 1, 24 bytes an element, used by step (read, write), corner (read)
  struct Frame gpu: 24 bytes, align 8
         0  dt: f32
         8  gravity: simd<f32, 2>
        16  count: u32
  struct Particle gpu: 24 bytes, align 8
         0  pos: simd<f32, 2>
         8  vel: simd<f32, 2>
        16  life: f32
  varying 0 color: simd<f32, 4>
  compute step(id: u32 = global id) workgroup 64 @15:13
    @16:9     if id >= frame.count
    @16:32      return
    @17:9     var p: Particle = ps[id]
    @18:9     p.vel += frame.gravity * splat(frame.dt)
    @19:9     p.pos += p.vel * splat(frame.dt)
    @20:9     p.life -= frame.dt
    @21:9     ps[id] = p
  vertex corner(id: u32 = instance, v: u32 = vertex) -> Position @24:12
    @25:9     let p: Particle = ps[id]
    @26:9     let offset: simd<f32, 2> = [simd(-1.0, -1.0), simd(1.0, -1.0), simd(-1.0, 1.0), simd(1.0, 1.0)][v]
    @27:9     return Position { clip: simd(p.pos + offset * splat(0.01), 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
  fragment shade(color: simd<f32, 4> = varying 0) -> simd<f32, 4> @30:14
    @30:59    return color
```

The first line is the shader's name and position; a line per binding
(its place, its size, the stages that use it and how); a block per gpu
struct (offsets right-aligned in 10 columns); a line per varying; then
per stage its header with each input's meaning, and one line per
statement, `@LINE:COL` padded to 10, indented two spaces a level (an
`else` on a line of its own at its `if`'s position, a match arm's values
and `=>` on one). An expression is printed with every conversion the
parser made written out (`splat(x)`, literals in their type: `2.0` for an
integer literal typed f32, a q literal with its raw value, `0.5[128]`),
parenthesised by Mote's precedence, swizzles in `xyzw`, and a `let` or
`var` with its type. A library module's shader is named with its module's
name. With an engine (§11) the engine's lines follow.

## 7. Lane Mote (`std/shader/parse.mt`)

doc.pdf: "A stage body is a restricted Mote, exactly as a program body is:
let/var, if/else, match, bounded for, arithmetic on f32, i32, u32, bool,
simd<T, 2..4> and mat<f32, N, M>, indexing into bound buffers, reads and
writes of bound textures, and the intrinsic set".

### 7.1 Types

| type | written | values |
|---|---|---|
| `bool` | `bool` | `true`, `false`, comparisons |
| `i32`, `u32` | `i32`, `u32` | 32-bit integers, **wrapping** (a lane does not trap: `+`, `-`, `*` wrap; `/` and `%` by zero give 0, as SPIR-V leaves it undefined and the CPU must not trap) |
| `f32` | `f32` | IEEE single precision, round to nearest even; no contraction into fused multiply-add on any engine; a subnormal is what the hardware makes of it: the CPU engines keep it, an Apple GPU flushes it to the zero of its sign (Metal and MoltenVK alike, docs/gpu.md §10.9); a NaN's payload and sign are no part of a lane's value |
| `q<I,F>` | `q<8,8>` … (16 or 32 bits) | the CPU-lanes engine's fixed point (§12.5): wrapping, `*` is `(a × b) >> F` (toward minus infinity), `/` is `(a << F) / b` (toward zero; by zero 0) |
| `simd<T, N>` | `simd<f32, 3>` | N lanes of a scalar T, N 2 to 4 |
| `mat<f32, N, M>` | `mat<f32, 4, 4>` | N columns of `simd<f32, M>`, N and M 2 to 4 |
| `[T; N]` | `[simd<f32, 2>; 4]` | a lane-local array, N 1 to 64 |
| a gpu struct | `Particle` | a binding's struct, by value |

`q` is refused by the GPU engines (`q<8,8> lanes are the CPU-lanes
engine's: engine 'spirv' has no fixed point`, and `engine 'msl'`).

### 7.2 Literals

An integer literal has no type until it is used (as in Mote,
docs/comptime.md §2): it takes the type of what it meets — the other
operand of an operator, the variable it initialises, the parameter of an
intrinsic, the field it fills — and must fit it; where nothing gives it
one it is `i32`. Literals that meet only literals (`simd(0.0, -9.8) *
0.25`, `2 * 3`) take the type the context wants, when it wants one: the
declared type of a `let`/`var`, the place an assignment writes, the
stage's result, the field of a literal (so `p.vel = simd(0.0, -9.8) *
0.25` is fixed point where `p.vel` is a `simd<q<8,8>, 2>`); else `i32`,
or `f32` when one of them is a decimal. A decimal literal is likewise `f32` or a `q<I,F>`; an
integer literal used as an f32 is that integer's nearest f32 (`2` → 2.0);
a decimal used as an integer is an error. A q literal is rounded to the
nearest step, half away from zero, from the literal's exact digits
(`frac`, `scale`, §5). `true` and `false` are `bool`.

### 7.3 Statements

A body is statements separated by line breaks or `;`; its last statement
may be an expression without `;`, the stage's result (`{ color }`, a call
of an intrinsic with a value too: `{ sample(t, s, uv) }`):

| statement | AST (`S`) |
|---|---|
| `let NAME = e`, `let NAME: T = e` | `Let(local, e)` (not mutable) |
| `var NAME = e`, `var NAME: T = e` | `Let(local, e)` (mutable) |
| `PLACE = e` | `Assign(place, e)` |
| `PLACE op= e` (`+ - * / % & \| ^ << >>`) | `AssignOp(op, place, e)` |
| `CALL` (an intrinsic with no result, or `atomic_add` for its effect) | `Eval(e)` |
| `if c { … } [else { … } \| else if …]` | `If(c, then, else)` |
| `for NAME in a..b { … }` | `For(local, a, b, body)` |
| `match e { P => …, … }` | `Match(e, arms)` |
| `return`, `return e`, a final expression | `Return(e)` |
| `break`, `continue` (in a `for`) | `Break`, `Continue` |

A **place** is a mutable local (`var`), a field or a lane of one (`p.vel`,
`p.vel.x`), an element of a local array, or an element of a writable
storage buffer and its fields (`ps[id]`, `ps[id].life`), and a swizzle of
several lanes of a vector place (`v.yw = simd(a, b)`, `p.vel.yx += d`:
each lane written, the value computed once). Writing a `let`
is `'p' is a let: declare it with var to change it`; writing a uniform,
push or read-only storage binding is `binding 'frame' is read-only in a
lane (a uniform)`.

`if` takes a `bool` (`an if takes a bool, not u32: compare it, as in x !=
0`). A `for` runs a counter `NAME` of the bounds' integer type (`i32` or
`u32`) from a up to b − 1; its bounds are evaluated once, before the
first pass. A `match` takes an `i32` or `u32` (or a bool); each arm's
pattern is one or more integer literals joined by `|`, or `_`; the arms
must cover every value (`_` last) and no value may appear twice; an arm's
body is a block or one statement, ended by `,` or a line break.

A compute stage returns nothing (`return` ends the invocation); a vertex
stage returns a `Position` literal on every path (`Position { clip: e,
@name: e, … }`, every literal of one stage with the same varyings); a
fragment stage returns a `simd<f32, 4>` on every path (`a fragment stage
returns simd<f32, 4> on every path; this one can end without a value`).

### 7.4 Expressions

Lowest precedence first, as in Mote: `||`; `&&`; `== != < <= > >=` (not
chained); `|`; `^`; `&`; `<< >>`; `+ -`; `* / %`; `as`; unary `- ! ~`;
postfix `.field`, `.xyzw` swizzles, `[index]`, `.len()`, `.read(c)`,
`.write(c, v)`; then a literal, a name, a call, a construction, `( e )`.

- **Names**: a local in scope (innermost first), a stage input, a
  binding. A uniform or push binding is a value of its struct; a storage
  binding is reached through `b[i]` and `b.len()` (its element count, a
  `u32`); a texture through `t.read(c)`, `t.write(c, v)` and `sample`.
- **Arithmetic** on two operands of one type; a vector with a scalar of
  its lane type is the scalar splatted to every lane (the AST writes the
  `Splat`); `*` of a matrix and a vector, two matrices, or a matrix and an
  f32 is the linear-algebra product. `+ - * /` on f32, q and integers; `%`
  on integers; `& | ^ ~` on integers and integer vectors; `<< >>` shift an
  integer (or integer vector) by an `i32` or `u32` count whatever its own
  signedness, a scalar count splatted to a vector's lanes, the count taken
  modulo 32 (`>>` arithmetic for i32); `&& || !` on bool; comparisons of scalars give bool (vectors are compared with
  `min`/`max`, `mix`: a lane has no vector of bools at 1.0).
- **Conversions** `e as T` between the scalar types and lane-wise
  between vectors of one width (f32 to an integer: toward zero, saturating,
  NaN 0, as Mote's `as` and SPIR-V's conversions on every engine Mote
  targets; integer to f32: nearest).
- **Construction**: `simd(a, b, …)` is a vector of the lanes of its
  arguments, scalars and vectors of one scalar type, 2 to 4 lanes in all
  (`simd(p.pos + offset * 0.01, 0.0, 1.0)` is a `simd<f32, 4>`); `mat(c0,
  c1, …)` a matrix of column vectors; `[a, b, …]` an array of one type;
  `S { f: e, … }` a gpu struct, every field once; `Position { clip: e,
  @name: e, … }` a vertex stage's result.
- **Swizzles**: `v.x`, `v.xy`, `v.zyx`, … (`x y z w`, or `r g b a`), one
  to four lanes of v, each below its width; a single-lane swizzle of a
  place is a place.
- **Indexing**: a local array or matrix (a column) by an integer; a
  storage buffer by an integer. An index out of range traps on the CPU
  engines (as Mote's indexing does) for a lane that is running; what a GPU
  does with one is the robustness its device gives (Vulkan's
  robustBufferAccess, which the SPIR-V engine asks for).

### 7.5 Intrinsics

| call | arguments | result |
|---|---|---|
| `dot(a, b)` | two `simd<f32, N>` | `f32` |
| `cross(a, b)` | two `simd<f32, 3>` | `simd<f32, 3>` |
| `normalize(v)`, `length(v)` | `simd<f32, N>` | the same, `f32` |
| `mix(a, b, t)` | f32 or vectors; t of a's type or f32 | a's type: `a + (b − a) × t` |
| `sin(x)`, `cos(x)`, `sqrt(x)`, `abs(x)`, `floor(x)` | f32 or a vector of f32 (abs: of i32 too) | the same |
| `min(a, b)`, `max(a, b)`, `clamp(x, lo, hi)` | numbers or vectors of one type (a scalar bound splatted) | the same: `a < b ? a : b` (`>` for max) lane by lane, `clamp` `min(max(x, lo), hi)`, on every engine (a NaN in a gives b, in b gives b; of two zeros, b) |
| `sample(t, s, uv)` | a texture, a sampler, `simd<f32, 2>` | `simd<f32, 4>` |
| `t.read(c)` | a texture, `simd<u32, 2>` or `simd<i32, 2>` | the format's value (`f32x4`, `u8x4`: `simd<f32, 4>`, `f32`, `u32`) |
| `t.write(c, v)` | a texture, a coordinate, the format's value | `()` |
| `atomic_add(place, v)` | an `i32` or `u32` element (or field of one) of a writable storage buffer, a value of its type | the old value |
| `barrier()` | — | `()`: every invocation of the workgroup reaches it before any goes on, and their storage writes before it are visible after it |
| `subgroup_sum(x)` | `f32`, `i32`, `u32` | the sum over the invocations of the subgroup that run |

`barrier` and `subgroup_sum` are compute-stage intrinsics; `barrier` is
at the top level of the stage's body (not inside an `if`, a `for` or a
`match`: on a GPU every invocation must reach the same barrier, `barrier
is at the top of a compute stage's body, where every invocation reaches
it`). A texture is a **sampled** texture when `sample` uses it and a
**storage** texture when `read` or `write` does; one used both ways is an
error (`texture 't' is sampled here and read as storage at 14:9; a
texture is one or the other`). An intrinsic an engine cannot lower is
that engine's error at the call (§11.2).

## 8. What a lane cannot do

doc.pdf: "What a lane cannot do is the list of what makes GPUs fast: no
data stacks, no references into host memory, no recursion, no unbounded
loops, no await, no indirect calls." Each is refused at the user's token
(the golden cases `test/shader/err_*.mt`):

| construct | error |
|---|---|
| a growing or capped array (`[T; ..N]`, `[T; >..]`), `push`, `pop` | `a lane has no data stack: '[u32; ..8]' grows at run time; a lane-local array has a fixed length, [T; N]` |
| `&x`, `&mut x` | `a lane has no references: '&' would point into memory a lane cannot reach; pass values` |
| a name that is no local, stage input or binding (a const, a static, a function of the module) | `'TABLE' is not a binding, a stage input or a local of shader 'p': a lane cannot reach host memory (bind it as a uniform or storage buffer)` |
| a call of a stage | `'step' is a stage of shader 'p': a lane cannot call a stage (no recursion on a GPU)` |
| a call of any other name | `'helper' is not an intrinsic: a lane calls only the intrinsics (dot, cross, normalize, …), not host functions` |
| a call through a value (`f(x)` for a local, `(e)(x)`, `fs[i](x)`) | `an indirect call: a lane calls only the intrinsics, by name` |
| `while`, `loop` | `a lane has no unbounded loops: 'while' may never end; write a bounded for i in a..b` |
| `for` over anything but a range | `a lane's for runs over a range a..b of integers` |
| `await`, `async`, `spawn`, `select` | `a lane cannot await: a GPU invocation runs to its end without waiting` (`spawn`, `select` likewise named) |
| `?`, `return … from`, a string, a closure or trailing block | named likewise (`a lane has no ?: …`) |

### 8.6 Limits

Each an error at the token that crosses it, naming the limit:
`MAX_STMTS` = 512 statements, `MAX_EXPRS` = 1024 expressions,
`MAX_ARGS` = 512 arguments, `MAX_LOCALS` = 64 locals, `MAX_TYPES` = 64
types, `MAX_LITS` = 256 literals, `MAX_ARMS` = 64 match arms,
`MAX_VARYINGS` = 16 varyings, `MAX_NEST` = 12 blocks and parentheses
open at once (a parenthesis costs the parser some 13 nested calls, one per
precedence level, so 12 keep its recursion inside the interpreter's 200
calls), all for one shader (`test/shader/err_limit_nest.mt`).

## 9. The lane AST (what the engines read)

`std.shader` (std/shader/ast.mt, all `pub`, all data; every function
`#[comptime]`). Indices are `u16` into the tables of `Lanes`, `NONE` =
0xFFFF; a `Range` is `first, len` into a table.

### 9.1 Types

```
pub enum Scalar { Bool, I32, U32, F32, Q(u8, u8) }    // Q(I, F): q<I,F>, I + F bits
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
pub struct Type { pub t: T, pub size: u32, pub align: u32, pub stride: u32 }
pub struct Field { pub name: [u8; ..40], pub ty: u16, pub offset: u32, pub sp: Span }
pub struct Struct { pub name: [u8; ..40], pub fields: Range, pub size: u32, pub align: u32, pub sp: Span }
```

`size`, `align` and `stride` are std430's (§3.2): a vector of 3 lanes is
12 bytes aligned 16 (a lane-local only); an array's `stride` its element
stride, a matrix's its column stride; `Void`, `Position`, `Texture`,
`Sampler` have size 0. The compiler puts the bindings' types first (in
binding order, each struct after the types of its fields); the parser
interns the rest (`intern`: one entry per distinct T), so two expressions
have the same type exactly when they have the same index. Indices of
`Header.types` stay valid in `Lanes.types`, which begins with them.

### 9.2 Bindings, stages, varyings

```
pub enum BindKind { Uniform, Storage, Texture, Sampler, Push }
pub struct Binding {
    pub name: [u8; ..40], pub kind: BindKind,
    pub ty: u16,            // uniform, push: the struct; storage: Array(elem, 0); texture: Texture(f); sampler: Sampler
    pub writable: bool,     // storage [T] (not &[T]); a texture some stage writes
    pub set: u8, pub slot: u8,   // descriptor set 0, binding number (push: 0, 0)
    pub sampled: bool,      // a texture sample() reads (else a storage texture)
    pub sp: Span,
}
pub enum StageKind { Compute, Vertex, Fragment }
pub enum Builtin { Varying, Id, LocalId, WorkgroupId, Instance, Vertex, Pixel }
pub struct Param { pub name: [u8; ..40], pub ty: u16, pub builtin: Builtin, pub location: u8, pub sp: Span }
pub struct Stage {
    pub name: [u8; ..40], pub kind: StageKind, pub sp: Span,
    pub workgroup: u32,     // compute: invocations a group; 0 otherwise
    pub params: Range,      // into params
    pub result: u16,        // Void, Position, Vec(F32, 4)
    pub first: u16, pub count: u16,   // the body's tokens (Header only)
    pub body: Block,        // Lanes only
    pub reads: u32, pub writes: u32,  // bit k: binding k read / written by this stage
    pub outs: u32,          // vertex: bit k: varying k in its Position
}
pub struct Varying { pub name: [u8; ..40], pub ty: u16, pub sp: Span }   // location = index
pub struct Header {
    pub name: [u8; ..40], pub sp: Span, pub fpu32: bool, pub gpu: bool,   // gpu: the program loads std.gpu (§13)
    pub types: [Type; ..MAX_TYPES], pub fields: [Field; ..MAX_FIELDS], pub structs: [Struct; ..MAX_STRUCTS],
    pub bindings: [Binding; ..MAX_BINDINGS], pub stages: [Stage; ..MAX_STAGES], pub params: [Param; ..MAX_PARAMS],
}
```

A vertex stage's `id` is `Builtin.Instance` and its `v` `Builtin.Vertex`;
a compute stage's `id` is `Builtin.Id`. A fragment varying's `location`
is its varying's index (0xFF for a built-in).

### 9.3 Statements and expressions

```
pub struct Block { pub first: u16, pub len: u16 }     // kids[first .. first + len]
pub struct Range { pub first: u16, pub len: u16 }
pub enum Un { Neg, Not, Inv }
pub enum Bin { Add, Sub, Mul, Div, Rem, And, Or, Xor, Shl, Shr, Eq, Ne, Lt, Le, Gt, Ge, LAnd, LOr }
pub enum Intr {
    Dot, Cross, Normalize, Length, Mix, Sin, Cos, Sqrt, Abs, Floor, Min, Max, Clamp,
    Sample, Read, Write, AtomicAdd, Barrier, SubgroupSum,
}
pub enum E {
    Lit(u16),              // lits[k]: its bits in the expression's type
    Local(u16),            // locals[k]
    Param(u16),            // params[k] (the stage's inputs)
    Bind(u8),              // bindings[k]: a uniform or push value; a storage buffer or texture as an operand
    Field(u16, u16),       // a struct value, fields[k]
    Swizzle(u16, u8, u8),  // a vector, count 1..4, lanes: lane j is (sel >> 2j) & 3
    Index(u16, u16),       // an array, matrix or storage buffer; the index
    Len(u8),               // bindings[k]'s element count (a storage buffer)
    Unary(Un, u16),
    Binary(Bin, u16, u16),
    Convert(u16),          // `as`: to the expression's type
    Splat(u16),            // a scalar to every lane of the expression's vector type
    Construct(Range),      // args: a vector's lanes (scalars and vectors), a matrix's columns, an array's elements, a struct's fields in field order
    Call(Intr, Range),     // args
    Position(Range),       // args: clip, then the stage's varyings in index order (Stage.outs)
}
pub struct Lit { pub bits: u64, pub text: [u8; ..40] }   // text: a Mote literal of the value in its type ("0.01", "2.0", "64")
pub struct Expr { pub e: E, pub ty: u16, pub sp: Span }
pub enum S {
    Let(u16, u16),           // local, value
    Assign(u16, u16),        // place, value
    AssignOp(Bin, u16, u16), // place op= value
    Eval(u16),
    If(u16, Block, Block),   // condition, then, else (len 0: none)
    For(u16, u16, u16, Block),   // counter local, from, to (exclusive), body
    Match(u16, Range),       // scrutinee, arms
    Return(u16),             // value; NONE in a compute stage
    Break, Continue,
}
pub struct Arm { pub pats: Range, pub default: bool, pub body: Block, pub sp: Span }   // pats: into pats (u64 values)
pub struct Stmt { pub s: S, pub sp: Span }
pub struct Local { pub name: [u8; ..40], pub ty: u16, pub mutable: bool, pub sp: Span }
pub struct Lanes {
    pub types: [Type; ..MAX_TYPES], pub fields: [Field; ..MAX_FIELDS], pub structs: [Struct; ..MAX_STRUCTS],
    pub bindings: [Binding; ..MAX_BINDINGS], pub stages: [Stage; ..MAX_STAGES],
    pub params: [Param; ..MAX_PARAMS], pub varyings: [Varying; ..MAX_VARYINGS],
    pub stmts: [Stmt; ..MAX_STMTS], pub kids: [u16; ..MAX_STMTS], pub exprs: [Expr; ..MAX_EXPRS],
    pub args: [u16; ..MAX_ARGS], pub lits: [Lit; ..MAX_LITS], pub locals: [Local; ..MAX_LOCALS],
    pub arms: [Arm; ..MAX_ARMS], pub pats: [u64; ..MAX_ARMS],
}
```

Children come before their parent in `stmts` and `exprs`; a block's
statements are contiguous in `kids`. Every expression has a type
(`Expr.ty`), every implicit conversion is explicit (`Splat`, an integer
literal's f32 bits), and `p op= v` keeps its operator (an engine may
evaluate the place once). A `Lit`'s `bits`: a `bool` 0 or 1, an `i32` its
two's complement in 32 bits, a `u32` its value, an `f32` its IEEE bits, a
`q` its raw value in I + F bits; `text` is how the dump prints it and
what a source-emitting engine writes. Locals are numbered across the
whole shader; a `for` counter is a local. Param indices are into the
shader's `params`, so `E.Param(k)` names one input of one stage.

## 10. Errors

Errors come from `error_at(sp, msg)` / `error_note(sp, msg, at, note)`
(docs/comptime.md §7): at the user's token, with no note pointing into the
library, so `mote check` and `mote lsp` show them at the body's line and
column. The first error ends that shader's parse.

## 11. Engines

An engine is a module of the standard library, `hal.engines.NAME` in
`std/hal/engines/NAME/` (as a program's, docs/program.md §10). The
compiler knows a shader engine by these names:

| name | kind | the compiler calls it |
|---|---|---|
| `#[comptime] lower(h: &Header, l: &Lanes) -> Image` | fn | after the lane parse, in the same evaluation |
| `Image` | struct | `lower`'s result, kept per shader. When it has a field `source: [u8; ..N]`, that is Mote source the compiler compiles as part of the shader's module (§13); otherwise it is the flash constant `S.image` the engine's runtime receives (task 91) |
| `#[comptime] dump(h: &Header, l: &Lanes, img: &Image, out: &mut Text)` | fn, optional | `mote check --shaders`, after std.shader's dump |
| `#[comptime] check_call(h: &Header, l: &Lanes, call: &Call)` | fn, optional | at every call of a handle's method (`Call`: `method: [u8; ..16]`, `stage`, `stage2` (the draw's fragment; 0xFF), `sp`): refuses with `fail` what the engine cannot do there (CPU lanes' `draw`) |

### 11.1 Which engine

doc.pdf: "the engine … chosen from the host manifest, never by the
developer." The engines:

| engine | module | stages | runs on | its output |
|---|---|---|---|---|
| `cpu_lanes` | `hal.engines.cpu_lanes` | compute | every part and host, `mote test` | Mote source: a kernel over `simd<T, 4>` lanes (§12, §13) |
| `spirv` | `hal.engines.spirv` | compute, vertex, fragment | Vulkan 1.2 (Linux; macOS through MoltenVK) | a SPIR-V module a stage and the handle over std.gpu's `gpu.vulkan` (docs/gpu.md §3, §4) |
| `msl` | `hal.engines.msl` | compute, vertex, fragment | Metal (macOS) | one Metal Shading Language source, compiled by the OS at load, and the handle over `gpu.metal` (docs/gpu.md §10) |

A shader's engine is:

- `cpu_lanes` under `mote test` (docs/tools.md §2: the test image runs
  with no GPU), and on every part (a part's CAPS has no GPU);
- on a host, the first of its manifest's `GPU` (docs/gpu.md §10.1):
  `msl` on macos-aarch64, `spirv` on the Linux hosts; a host whose
  manifest lists none takes `spirv` when its `CAPS.gpu` is true and
  `cpu_lanes` when it is false; on a host std.gpu's backend for the CPU-lanes
  engine is `gpu.cpu`, no device (docs/gpu.md §11), so a program with
  std.gpu runs there too;
- none under a plain `mote check` with neither `--target` nor `--host`:
  the shaders are parsed and dumped, and need none.

As with a program's engine (docs/program.md §10.2), the project may pick
another engine the host offers: `[shader] engine = "NAME"` in mote.toml
(one for the program's shaders: std.gpu has one backend in an image), or
`--shader-engine NAME` on the command line, which wins, as `--exec` does
over `[std] exec`. NAME is one of the host's `GPU` or `cpu_lanes`, which
every host runs; another is an error naming what the host offers
(`mote.toml: [shader] engine = "msl": host linux-aarch64 offers 'spirv',
cpu_lanes (its manifest's GPU, docs/shader.md §11.1)`,
`test/msl/err_toml_engine/`; `--shader-engine msl: host linux-aarch64
offers …`, `test/msl/err_engine_cli.mt`). `[shader]` takes `engine` and
no other key. **Decision (task 93):** macOS defaults to Metal (every Mac
has it, no translation layer, and nothing to install, where MoltenVK is a
Homebrew package), with Vulkan through MoltenVK the second engine of its
manifest, chosen by `[shader] engine = "spirv"`; both are built and run
by the gate on the Mac (docs/gpu.md §10.7). The choice stays the
manifest's: the developer picks only among what it lists, and a program
written for one engine runs unchanged on the other (the same handle
API, the same std.gpu, the same lane semantics bit for bit).

`shader_pick_engine` (src/shader.c) makes the choice, reading the
manifest's `GPU` from its syntax (`shader_host_gpu`: the driver needs it
before the program is resolved, as CAPS.programs is read for a program's
engine) and `[shader] engine` quietly (`ct_toml_shader_engine`; the
full read, `toml_shader_key` in src/comptime_io.c, reports what is wrong
with the table); the driver loads `hal.engines.E` for it before
resolving (`shader_engines_load`), so an engine's code is checked only on
a target that may use it, and std.gpu's backend follows the engine
(docs/gpu.md §10.1). A shader that is never loaded (no `S.load(…)`) is
parsed and dumped but not lowered. An engine the standard library does
not have is `shader 'particles' needs engine 'spirv', which the standard
library loaded here does not have (std/hal/engines/spirv)`, at its load.

### 11.2 Capability errors

An intrinsic or a type an engine has no lowering for is the engine's
error at the user's token, naming the engine (doc.pdf: "a body that uses
one an engine lacks is a compile error naming the engine and the line, as
with program"): `engine 'cpu_lanes' has no textures: 'sample' needs a GPU
engine` and so on (§12.6).

## 12. The CPU-lanes engine (`std/hal/engines/cpu_lanes/`)

doc.pdf: "a std.simd loop over the body, one lane per element … compute
stages only; atomic_add and barrier become ordinary operations in a
sequential loop … The CPU engine is not a toy: a compute stage is a
correct SIMD kernel on any host, so the particle step above runs under
mote test with no GPU, runs on a Raspberry Pi with no driver, and is the
same source that runs on the card. On a Tier 1 part with no f32, a
compute stage over q<I,F> lanes lowers the same way. Graphics stages need
a real GPU and the compiler says so."

The engine's `lower` writes Mote source (§13): for each compute stage a
kernel function that runs the stage over the dispatch range `W` lanes at
a time, every lane-varying value a `simd<T, W>`, plus the handle's code.
The compiler compiles that source with the program, by the same front
end, passes and backends as the user's code, so the kernel is a real
function of the image: `mote size` counts it, `mote size --why` explains
its SIMD lowering, the stage `simd` splits or scalarises it per target
(docs/simd.md §5).

### 12.1 Lanes and the loop

`W` is `LANES`, 4 (a `simd<f32, 4>` is a NEON or SSE register; on the
RP2350 the stage `simd` makes it four scalar operations, docs/simd.md §5).
The kernel of a compute stage with workgroup G, dispatched with `groups`
(the function carries `#[noinline]`, docs/passes.md §9, so that it stays
one function, the one `mote size --shader` measures):

```
#[noinline]
pub fn S__run_STAGE(h: &mut S__Lanes, groups: u32) {
    let bK = the slice of each storage binding K the stage uses (a trap when it is not bound)
    for wg in 0 .. groups:
        for each phase between barriers (§12.3):
            for c in 0 .. G, step W:
                id_ = wg × G + c + (0, 1, 2, 3), lid_ = c + (0, 1, 2, 3)
                ex_ = al_ = the lanes below G (the first phase; else as the last left them)
                the phase's statements, if-converted under ex_ (§12.2)
}
```

`ex_` is the lanes that run here, `al_` the lanes still alive (not
returned), both a lane's bits in a `simd<u32, 4>` (all ones or zero);
`bkN` and `ctN` the lanes that left for loop N by `break` and `continue`.

### 12.2 Values, masks and statements

A value is **uniform** (the same in every lane: literals, a uniform or
push binding's fields, `workgroup_id`, a storage element at a uniform
index, a local only assigned uniform values where every lane runs) or
**varying** (what depends on `id` or `local_id`, a storage element at a
varying index, a varying local). `analyze` finds the locals that stay
uniform by a fixed point over the stage's body. Uniform values are Mote
scalars; varying scalars are `simd<T, 4>` (a bool a mask's bits in a
`simd<u32, 4>`, a q its raw value sign-extended in a `simd<i32, 4>`); a
vector of N lanes is N such values (structure of arrays), a struct one per
field, a matrix one per column and row, a lane-local array one per
element.

- `if c` with a varying `c` runs each branch under `ex_ & c` (`& ~c`),
  when any lane of that runs; a uniform `c` is an ordinary `if`.
- an assignment to a local where not every lane may run (inside a varying
  `if`, after a varying `return`, `break` or `continue`) is
  `mask.select(new, old)` (the mask a comparison of a vector of the
  value's lane type built from the running lanes' bits); such a local is
  varying. `return` takes its lanes out of `al_` and `ex_`; `break` and
  `continue` out of `ex_` until the loop's next pass (`continue`) or its
  end (`break`).
- a `for` is a loop that runs while any lane of `ex_` does: with uniform
  bounds its counter is a scalar, with a varying one a `simd<T, 4>` and the
  lanes past their end drop out of `ex_`.
- a `match` is a chain of `if`s on the arms' values.
- a lane-local array or matrix indexed by a varying (or uniform, not
  constant) index is a chain of selects over its elements; written there,
  each element under the index's test.
- a load from a storage buffer reads, for each lane of `ex_`, its element
  (the bounds check per lane: an index past the buffer's length in a lane
  that runs traps, as Mote's indexing does); at a uniform index, the one
  element once, when any lane runs. A store writes each running lane's
  element in lane order (the element read, the components the place
  covers changed, the element written back).
- `atomic_add(place, v)` is, lane by lane in lane order, the old value
  read and the sum written: its sequential meaning.
- arithmetic is the simd operation of the type: `+ - * /` on f32 vectors,
  `+% -% *%` on integer vectors (lanes wrap, §7.1); integer `/` and `%`
  lane by lane, 0 for a zero divisor and the least i32 divided by -1
  wrapping; a shift by a uniform count the vector's, by a varying count
  lane by lane; conversions lane by lane; `dot`, `cross`, `length`,
  `normalize` (by `sqrt`), `mix` of the components, `min`, `max`, `clamp`
  and `abs` a compare and a select lane by lane (not a vector's `min`,
  whose NaN NEON and SSE take differently), `sqrt`, `sin`, `cos`, `floor` the runtime's functions
  (`math.mt`, called a lane at a time; sqrt within an ulp,
  sin and cos Cephes' within 2^-22 for |x| below 8192, floor exact, a zero its own sign).

The kernel reads the bound buffers through the slices kept in the handle
(§13) and the uniforms from the handle's copies.

### 12.3 barrier

`barrier()`, at the top of the body (§7.5), divides it into **phases**:
the kernel runs the first phase for every pass of the workgroup, then the
second for every pass, and so on — every invocation's storage writes before
the barrier are done before any invocation goes on, which is what the
barrier promises. The lanes alive (`al_`) and every local one phase
declares and a later one reads are kept per pass of the workgroup in an
array (`sa_`, `svK_c`, G / 4 entries) at a phase's end and read back at the
next one's start; a lane turned off by a `return` before a barrier stays
off after it. At most 16 barriers in a stage. `subgroup_sum(x)` is the sum
over the lanes of the pass that run (the CPU's subgroup is the 4 lanes of
a pass), in lane order (`test/shader/lanes/tests/semantics.mt`: an
invocation reads its mirror's write across a barrier, and counts its
pass's lanes).

### 12.4 Bit for bit

The f32 operations are IEEE's in both the kernel and scalar Mote code:
`+ - * /` round to nearest even on every lane, no backend contracts a
multiply and an add, and a `simd<f32, 4>` operation is lane for lane the
scalar one (docs/simd.md §3.1). So a compute stage on the CPU engine and
the same arithmetic written in scalar Mote agree to the last bit:
`test/shader/lanes/tests/particles.mt` runs the particle step sixty times
over 1000 particles and compares every component with the step written in
scalar Mote, equal and a zero of the same sign (`test/shader/run.sh`, on
macos-aarch64, linux-aarch64 and linux-x86_64).

### 12.5 Fixed point

A gpu struct with `q<I,F>` fields (`q<8,8>`) makes the stage's arithmetic
fixed point: the kernel holds a varying q in `simd<i32, 4>` (the raw value,
sign-extended), adds and subtracts with `+%`/`-%` and then sign-extends
from I + F bits, multiplies as `(a *% b) >> F` (a 32-bit q's product in
64 bits), divides as `(a << F) / b` in 64 bits, and stores it back
truncated to I + F bits: wrapping, as §7.1 says. The RP2350's particle step
over `q<8,8>` lanes (`test/shader/rp2350/tests/fixed.mt`) is that code on
the Cortex-M33, in the simulator, against the step on the raw values in
scalar Mote. On a part without f32 (`Header.fpu32`, its CAPS.fpu32) an
f32 value in a compute stage is refused at it (`engine 'cpu_lanes' on a
part without f32 (CAPS.fpu32): this value holds f32; a lane computes in
q<I,F> there`, `test/shader/err_f32_part.mt`); the engine's f32 runtime
(`math.mt`) is not loaded there (`math.avr.mt`).

### 12.6 What it refuses

At the user's token, naming the engine:

- `vertex` and `fragment` stages are lowered by no CPU engine: a `draw`
  is refused at its call by the engine's `check_call` (`engine 'cpu_lanes'
  runs compute stages only: draw needs a GPU engine (a host whose
  CAPS.gpu is true, docs/shader.md §12.6)`, `test/shader/err_draw_cpu.mt`);
  a graphics stage that is never drawn is parsed and dumped, and costs
  nothing.
- textures and samplers: `sample`, `read`, `write` in a compute stage
  (`engine 'cpu_lanes' has no textures: …`, `test/shader/err_texture_cpu.mt`).

## 13. The generated source and the handle

The engine's Image is `{ source: [u8; ..262144] }` (`MAX_SOURCE`: a source
that would be longer is `engine 'cpu_lanes': the shader's generated source is
over MAX_SOURCE = 262144 bytes`, at the shader; the GPU engines check
their sources and modules against their caps likewise): Mote source for the
shader's module, written for one shader (`S` its name):

```
// hal.engines.cpu_lanes: shader particles, 4 lanes (docs/shader.md §13)
use hal.engines.cpu_lanes as particles__rt

pub type particles__F = simd<f32, 4>
pub type particles__I = simd<i32, 4>
pub type particles__U = simd<u32, 4>

pub struct particles__Lanes {
    frame: Frame,                        // a uniform's copy, made at the bind
    ps: Option<&mut [Particle]>,         // a storage buffer, the bound slice
    unused__: u8,
}

pub fn particles__load() -> particles__Lanes { … }
pub fn particles__bind_frame(h: &mut particles__Lanes, v: &Frame) { h.frame = v }
pub fn particles__bind_ps(h: &mut particles__Lanes, v: &mut [Particle]) { h.ps = Some(v) }
pub async fn particles__readback(h: &particles__Lanes) {}
pub fn particles__run_step(h: &mut particles__Lanes, groups: u32) { … the kernel … }
```

`mote check --shaders` with an engine prints the whole source after the
lane AST (`test/shader/source.mt`). When a binding's gpu
struct is another module's, the compiler puts `use M.{Name}` before the
engine's text, so the generated file names it as the shader's file does.
A kernel names a value's components `tN_c` (temporaries) and `vK_c` (the
lane AST's locals), each a scalar where it is uniform and a
`simd<T, 4>` where it varies, and writes the lane AST's position of each
statement as a comment.

The **front end** reads it twice (`src/driver.c`, `front_end`): when the
comptime pass of a program finds an engine's source that the program does
not hold yet, the program is loaded again with that source as a file of
the shader's module (`<shader NAME>`, kept by the driver across the
reload), and checked again; the second pass makes the same source and
goes on. The first pass stops after the comptime pass, so the second
pass's warnings of the passes up to it at the user's files are those the
first printed, and are not printed again (`diag_keep_warnings`); the
passes after it run in the second pass only, and print everything. An
error in the generated file is an engine's bug, printed at that file
(`mote check --shaders` prints the source). Under the first pass the
dumps (`--layout`, `--comptime`, …) go to a buffer that is printed only
when no second pass follows.

**The handle.** In the second pass `Shader<S, Loaded>` *is* the struct
`S__Lanes` (`t_shader` in `src/types.c` gives the struct when the shader's
module declares it), and the type checker turns each method into a call of
the generated function before it types the call (`shader_glue_call` in
`src/check.c`), so root inference, the call graph and the IR see ordinary
calls (`src/ir_lower.c` has nothing of its own for them):

| method | call |
|---|---|
| `S.load(…)` | `S__load()` (the device, a GPU engine's, is not evaluated); `S__load(dev)` when the engine's `S__load` takes one parameter, the device (the Vulkan engine's, docs/gpu.md §4.4: `load()` without it is `shader 'S' runs on engine 'spirv', which takes the device it runs on: load(&mut gpu)`) |
| `h.bind(b = e, …)` | `S__bind_b(&mut h, e)` for each argument in order (the receiver, a place, named again for each) |
| `h.dispatch(stage, groups = n)` | `S__run_stage(&mut h, n)` |
| `h.draw(V, F, …)` | on an engine whose source has `S__load` with a device: `S__draw_V_F(&mut h, instances, vertices, S__TOP_T, blend, depth)`, the defaults the source's `S__INSTANCES` (1), `S__VERTICES` (3), `TriangleList`, `false`, `false`; the CPU-lanes engine refuses a draw (§12.6) |
| `h.submit()` | `S__submit(&mut h)` when the source has it (a GPU engine's: std.gpu's `flush`, docs/gpu.md §10.8); else nothing |
| `h.readback(&b)` | `S__readback(&h)`, or `&mut h` when the source's readback takes `&mut` (the Vulkan engine's submits through the handle's device): a future that is ready at its first poll on the CPU engine, after the frame's fence on a GPU |

On the Vulkan engine a storage binding takes `&gpu.Buffer<T>` (`&mut`
when read-write) and nothing else: its storage is GPU memory (`binding
'items' of shader 's' takes &mut gpu.Buffer<Item> on engine 'spirv', whose
storage is GPU memory, not &mut ram [Item; 4]`, `test/spirv/err_bind_type.mt`).
A program that loads std.gpu binds std.gpu's buffers on every engine, so
that it runs unchanged on each: on the CPU-lanes engine too
(`Header.gpu`, set by the compiler when the program has the module `gpu`)
the generated bind takes `&mut gpu.Buffer<T>` (`&` read-only) and keeps
`gpu.values_mut(v)`, the buffer's values as a slice of its mapping
(docs/gpu.md §11), its handle's field `Option<&mut mapped [T]>`; a host
array bound there is `binding 'items' of shader 's' takes &mut
gpu.Buffer<Item>: a program that uses std.gpu binds its buffers on every
engine, 'cpu_lanes' too, not &mut ram [Item; 4]`
(`test/shader/err_bind_gpu_cpu.mt`). A program without std.gpu binds
slices and arrays there, as before.

The first pass checks what the user wrote (§3, §4: the types, the
varyings, the bindings bound before a dispatch, root inference's view of
a bind); the second checks the generated code, which an engine makes
correct by construction.

## 14. Run time and `readback`

Every method completes before it returns: `dispatch` runs the whole
dispatch, so the buffers hold its results when it returns, and
`readback`'s future is ready at once. A program written for a GPU, where
a dispatch is queued and `readback` waits for the fence, runs the same
on the CPU engine.

## 15. `mote size --shader NAME`

After the image is built, per stage of shader NAME (doc.pdf's "Cost
model"), on a host or an Arm or RISC-V part (`test/shader/size/`):

```
shader particles on cpu_lanes (4 lanes)
  stage          bytes  instrs  checks  uniform  storage
  step            2424     606       8       24       48 a lane
  corner       (a vertex stage: a GPU engine's)
  shade        (a fragment stage: a GPU engine's)
```

the bytes of the stage's kernel function (`S__run_STAGE`, kept a function
by its `#[noinline]`) as the backend laid it out, its instructions (an
AArch64 word each; x86-64 decoded by the encoder's disassembler; Thumb
and RV32 by halfword, 32-bit encodings counted once, a literal pool's
words counted as halfwords), the checks left in it (`mote size --checks`'
for the function: the per-lane bounds checks of its loads and stores),
and the bytes of uniforms a dispatch reads (each uniform or push struct
the stage uses, once) and of storage a lane reads and writes (an element's
stride for a read, again for a write). A stage the program never
dispatches is `-` (not in the image). On an engine whose Image holds a module per
stage (the SPIR-V engine's `words`, `first`, `len`, task 91), each stage's
row is its module instead: its bytes, its instructions (a SPIR-V
instruction's first word holds its word count, past the 5-word header),
no checks column, and the uniform and storage bytes an invocation moves,
vertex and fragment stages included (`shader particles on spirv (a module
a stage)`). On the Metal engine, whose Image holds one source and each
stage's part of it (`msl`, `msl_first`, `msl_len`, task 93), a stage's
row is its part: the bytes of its I/O structs and function, the lines
in it that end in `;` (a declaration or statement each: every operation
is one, docs/gpu.md §10.2), the bound checks of its storage accesses (its
`< n_NAME` guards), and the same uniform and storage bytes (`shader
particles on msl (a source the OS compiles, 4362 bytes)`,
`test/msl/size.mt`). The register pressure doc.pdf names
is a GPU engine's report; the CPU engine's kernel is ordinary code, whose
frame `mote size` prints.
