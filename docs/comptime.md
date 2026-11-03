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
  call, as part of whichever evaluation calls them.

Results stay on `decl->val` (constants) and `node->val` (`comptime`
expressions) for the IR. `mote check --comptime` prints them.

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
- **Memory**: bytes of values live at once. Memory is reclaimed by loop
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

Fixed limits, each a clear error: 200 nested calls (so unbounded
recursion names the function), 4 000 nested evaluations, 4 096 live locals,
2²⁴ elements per value.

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
- `bytes.as(T)` reads bytes as values laid out like `T` (`[T]`: back to
  back, the length a multiple of `T`'s size; otherwise exactly one `T`).
- `io.exec` is parsed but refused by the type checker, wherever it
  appears.

## 5. mote.lock

Every file read is recorded in `mote.lock` beside `mote.toml`:

```toml
# mote.lock: files read at compile time, written by mote. Do not edit.
version = 1

[[read]]
path = "assets/font.bin"
size = 1234
sha256 = "…"
```

Entries are sorted by path; paths are relative to the project directory
(with `../` for allowed directories outside it), so the file is the same
on every machine. It is written only when the run reported no error, only
if a file was read or a lock exists, and only when its content changes —
an unchanged tree leaves it byte-identical, timestamp included. Nothing in
Phase 1 reads it back; it records what a build depended on.

## 6. Layout

`comptime_to_bytes` writes a value in the target's layout (AVR:
little-endian; `u16be` and friends big-endian), with the field offsets of
the type checker's layouts: structs per their layout rule, tuples,
fixed and capped arrays (with the length prefix), fieldless and payload
enums, `Option` and `Result` (a tag byte, `1` meaning `Some` / `Err`). A
top-level `[T]` writes its elements. References, units and `varint` have
no compile-time layout yet.
