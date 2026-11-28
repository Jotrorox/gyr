# Comptime — the specification of `src/comptime.c`

This file is the spec of the comptime interpreter (Phase 1, task 9). The
code follows this file; when they disagree, the code is wrong or this file
is changed first, in the same commit.

The pass runs after root inference reported nothing, so every expression
it meets has a type and every name a decl. It evaluates:

- every `const` initialiser, in every module, lazily: a constant used
  before its declaration is evaluated on first use, and a constant whose
  value depends on itself is an error at the use that closes the cycle;
- every register's address (`reg NAME @addr`), for the manifest pass
  (docs/manifest.md);
- every `comptime e` in a function body, except in functions whose
  comptime expressions depend on comptime parameters (type functions,
  generic functions, functions with a `T: type` parameter); those run per
  call, as part of whichever evaluation calls them;
- every `program` block's body, through std.program's parser (§7,
  docs/program.md);
- every `shader` block's stage bodies, through std.shader's parser, and
  each loaded shader's lowering on its engine (docs/shader.md §5, §11).

Results stay on `decl->val` (constants) and `node->val` (`comptime`
expressions) for the IR. `mote check --comptime` prints them.

A type function called where a type is written (`type V = Simd(u8,
16)`) is not run here: the checker binds its parameters and reads its
body, one type expression, as the type (docs/simd.md §2.2). std.cpu's
`require(F)` evaluates to `()` (the checker keeps the build fact,
docs/simd.md §9); its `has(F)` is refused here, since its answer is the
instruction set of the function it is lowered in.

Statics are not evaluated here; their initial values belong to the IR.

## 1. Values

| kind | holds |
|---|---|
| unit, bool | — |
| int | the bits and the Mote integer type (width, signedness, byte order) |
| unit quantity | Duration in ns, Frequency in Hz, Voltage in mV, Cycles |
| type | an interned `struct type` |
| array, tuple, struct | elements / fields in declaration order |
| enum, Option, Result | variant and payload |
| fn | the function's node |
| reference | the cell it points at |
| range | its bounds |

Values have value semantics: binding, assigning, passing and storing copy.
A reference copies shallowly and keeps pointing at the same cell. Strings
are byte arrays (printed as `"..."`). `undefined` is the all-zero value of
its type.

## 2. Integers

- **Untyped until stored.** An integer literal or an untyped constant
  (`const F_CPU = 8000000`) is a signed 64-bit integer with no width. It
  takes one where it is stored (binding, field, element, argument, result,
  constant) and must fit there: `300` into a `u8` is an error at the
  expression. An operator with one typed operand computes in that type
  (the literal must fit it). This is what makes
  `const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)` exact.
- **Exact width, checked.** `+ - * /` overflow is an error naming the
  operands and the type. `/` and `%` by zero are errors; division
  truncates toward zero. `+% -% *%` wrap; `+? -? *?` give `None` on
  overflow. Width-dependent operators on untyped operands (`~`, the
  wrapping and checked operators) use the type the checker gave the
  expression, so `const NOT: u8 = ~0x0F` is `240`.
- **Shifts** take the left operand's type. Bits shifted out are dropped
  (the CRC idiom `crc << 1` depends on it); a shift by the width or more,
  or by a negative amount, is an error.
- **`as`** truncates or sign-extends to the target width; it also turns a
  `bool` into 0/1 and a fieldless enum into its tag value.

## 3. Budget

Each top-level evaluation (one constant, one `comptime` expression) has two
budgets; a constant evaluated because another one uses it counts against
the user's budget.

- **Steps**: one per evaluated expression or statement, per loop
  iteration and per pattern test. Going over aborts at exactly the budget:
  an evaluation needing N steps passes with budget N and fails with N − 1.
  The message names the budget.
- **Memory**: bytes of values live at once. A capped array (`[T; ..N]`)
  holds the elements it has, its room doubling as it is pushed to, up to
  N: so `[u32; ..1000000]` with three elements costs three, not a million
  (`test/comptime/budget/capped.mt`). Memory is reclaimed by loop
  iteration: each nesting level of loop iterations has a scratch arena,
  reset when an iteration ends. A value that outlives its iteration is
  copied out: a store into an older variable goes to that variable's
  level, a `break` or `return` value moves one level up when its loop
  ends, results go to the program's arena. So a long loop runs in constant
  memory, while data a program builds (and files it reads) count.

Defaults: 10 000 000 steps and 64 MiB, set per project:

```toml
[comptime]
budget = 1_000_000   # steps per evaluation
memory = 16777216    # bytes per evaluation
allow = ["../shared/assets"]
```

The same read of mote.toml takes the tables later passes own: `[build]
mono_budget` (docs/passes.md §3), `[target] opt` (docs/avr.md §1),
`[target] device` and `clock` and `[target.PART] clock`
(docs/manifest.md §13: the interpreter puts the configured clock into a
manifest's `DEVICE` as it evaluates it), and `[flash]` (docs/flash.md
§2).

Fixed limits, each a clear error: 200 nested calls (so unbounded
recursion names the function), 4 000 nested evaluations, 4 096 live locals,
2²⁴ elements per value.

`return e from f` (docs/calls.md §5) leaves every running call up to
the innermost running call of f, whose result is e (`Err(e)` when the
checker marked the return as wrapping), as a `return` leaves one call; a
loop in between ends, its value moving up a level like a `return`'s. A
return that finds no call of f running in its evaluation is an error at
the evaluation: `'return ... from f' found no call of 'f' inside the
value of 'C'` (or `inside this comptime expression`); docs/calls.md
§5.2 checks function bodies, and a constant's initialiser is none
(`test/comptime/return_from.mt`, `err_return_from.mt`).

Anything that cannot run at compile time is an error at the expression:
statics, extern and async functions, `await`, `spawn`, `select`, trailing
blocks, parameters of the function around a standalone `comptime`.

## 4. Files

`io.read(path) -> Str`, `io.read_bytes(path) -> [u8]` and
`io.read_csv(path) -> [[Str]]` read a file at compile time.

- A relative path is relative to the **project directory**: the directory
  of `mote.toml`, or the first input's directory when there is none.
- The file must be under the project directory or a directory listed in
  `[comptime] allow` (relative to the project directory). This is checked
  on the lexically normalised path, so a path outside is refused whether
  or not it exists, and again on the resolved path, so a symbolic link
  cannot lead out. The error names the path as written.
- `io.read_csv` splits rows at `\n` (dropping a `\r` before it) and fields
  at commas; `"..."` quotes a field and `""` inside it is one quote.
- A constant of type `[T]` has the length of its value: `const PAGE: [u8]
  = comptime io.read_bytes("index.html")` is a `[u8; N]` in flash, N the
  file's bytes, wherever the program uses it (`&PAGE` as a slice,
  `PAGE[i]`, `PAGE.len()`, `for b in PAGE`): `const_static` in
  `src/ir_lower.c` gives the constant's static the value's length, as a
  `[T]` local has its literal's (docs/ir.md §4). So a file, or a string
  whose bytes nobody wants to count, is a constant without a length
  written (`test/comptime/embed/`, `test/http/corpus.mt`).
- `bytes.as(T)` reads bytes as values laid out like `T` (`[T]`: back to
  back, the length a multiple of `T`'s size; otherwise exactly one `T`).
- `io.exec` is parsed but refused by the type checker, wherever it
  appears.

## 5. mote.lock

Every file read is recorded in `mote.lock` beside `mote.toml`, after the
project's dependencies (`[[dep]]`, docs/deps.md §5):

```toml
# mote.lock: the dependencies and the files read at compile time, written by mote. Do not edit.
version = 1

[[read]]
path = "assets/font.bin"
size = 1234
sha256 = "…"
```

Entries are sorted by path; paths are relative to the project directory
(with `../` for allowed directories outside it), so the file is the same
on every machine. It is written only when the run reported no error, only
if a file was read, a dependency resolved or a lock exists, and only when
its content changes — an unchanged tree leaves it byte-identical,
timestamp included. The `[[read]]` entries are not read back; they record
what a build depended on. The `[[dep]]` entries are: they pin each git
dependency's commit, and `--locked` refuses a dependency without one
(docs/deps.md §5).

## 6. Layout

`comptime_to_bytes` writes a value in the target's layout (AVR:
little-endian; `u16be` and friends big-endian), with the field offsets of
the type checker's layouts: structs per their layout rule, tuples,
fixed and capped arrays (with the length prefix), fieldless and payload
enums, `Option` and `Result` (a tag byte, `1` meaning `Some` / `Err`). A
top-level `[T]` writes its elements. References, units and `varint` have
no compile-time layout yet.

## 7. Comptime-only functions, built-ins, and program bodies

**`#[comptime]`** on a `fn` (only there: `#[comptime] belongs on a fn`)
says only the interpreter runs it. The IR never lowers it, eagerly or on
demand (`ir_lowered_alone` is false), so it may use what only the
interpreter has (capped arrays of structs grown by `push`, recursion
bounded by the 200 calls above, comparisons of byte slices); a call the
IR would have to lower is an error at the call: `'square' is
#[comptime]: it runs only at compile time, and this call is not inside a
comptime evaluation` (`test/comptime/comptime_fn.mt`,
`test/ir/err_comptime_call.mt`). The parser takes the keyword as the
attribute's name.

**Built-ins.** A standard-library `#[intrinsic]` function without a
body is run by the interpreter when it knows the name:

- `error_at(sp: Span, msg: &[u8]) -> never` reports msg as an error at
  sp — a struct whose first three fields are `file`, `start` and `end`
  (std.program's `Span`) — and ends the evaluation, with no "while
  evaluating" note: the error is the user's, at their token;
- `error_note(sp, msg, at, note) -> never` does the same with a note at
  a second span.

- `hw.has(T) -> bool` (std.hw, `#[comptime]`, docs/accel.md §7):
  whether the part's manifest lists an engine for the accelerated trait
  T (a trait of a standard-library module that states `ACCEL`); its
  argument names a trait, which the type checker takes in place of a
  value (`hw.has takes a trait, as in hw.has(Sha256)`), and anything but
  an accelerated trait is `hw.has takes an accelerated trait …` at it.

Any other name is `'f' is declared #[intrinsic], but the comptime
interpreter has no built-in of that name`.

**Program bodies** (docs/program.md §5). After the constants and
comptime expressions, when they reported nothing and a program block
exists, `comptime_run` hands its state to `program_bodies`
(`src/program.c`) through a small interface (comptime.h): `ct_begin`
starts one evaluation (budgets reset, its origin, its module),
`ct_eval` evaluates an expression as a type, `ct_call` calls a function
with argument values, `ct_agg`, `ct_scalar` and `ct_ref` make values in
the evaluation's scratch level, `ct_store` copies one into a slot,
`ct_keep` into the program's arena, and `ct_quantity` reads `375.ns()`
with the interpreter's own unit table. Each program is one evaluation
with the project's budgets, as a constant is.
