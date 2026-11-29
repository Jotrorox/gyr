# program — the construct, its header, its handle, and the body parser

This file is the spec of the `program` construct: the parser's part
(`src/parse.c`, `parse_program`), the type checker's (`src/check.c`: the
header lines and the handle), the pass that hands each body to the
standard library and to its engine (`src/program.c`, `src/program.h`),
the comptime interface it uses (docs/comptime.md §7), `gyr check
--programs`, the library itself, `std/program/` (`token.gyr`, `parse.gyr`,
`dump.gyr`: the sequence grammar, the AST, cycle costs and the `balanced`
check; Phase 2 task 38), and the engine interface with its first engine,
PIO (`std/hal/engines/pio/`: the lowering, budgeting, pioasm, the
handle's runtime; the IR lowering of handle calls in `src/ir_lower.c`,
the pin claims in `src/manifest.c`; task 39, §10–§15). The cpu engine
(`std/hal/engines/cpu/`, task 40, §17; the contract's check in
`src/contract.c` and `src/stack.c`, the intrinsic `run_code` in the
backends) is the second engine behind §10's interface, the one every part
has. The code follows
this file; when they disagree, the code is wrong or this file is changed
first, in the same commit.

doc.pdf, "Programmable state machines": "Gyr exposes that idea as exactly
one thing, the program construct, with one body language and one handle
type. Which engine runs it is the compiler's choice from the manifest";
"The body is a restricted subset of Gyr, not an assembly language: let,
loop, if/else, wait N (cycles), pin reads and writes, in/out streams with
next()/push(), irq N, and bit shifts. Every statement costs one cycle and
wait N costs N, so the compiler tells you the exact timing of each path and
refuses a body whose two branches take different times if you ask for
balanced." The concept's decision is that the body grammar lives in the
standard library, so it can grow after the freeze; the plan (task 38): "the
compiler hands the comptime interpreter the token range it captured for a
program body … and std/program/parse.gyr turns it into a small AST of
sequence statements … with cycle costs attached and source spans carried
through so errors point at the user's line, not the library's. The header
lines (clock, in, out) are parsed by the compiler because the type checker
needs the pin and stream types."

## 1. A program

```
program ws2812 {
    clock 8.mhz()                       // one cycle = 125 ns
    out data: 1 pin                     // one output pin, driven by the program
    in  tx: u32 shift left 24           // word stream from the CPU, 24 bits used
    loop {
        let b = tx.next()               // 1
        data = 1                        // 1
        wait 2                          // 2: high for 3 cycles = 375 ns (T0H)
        data = b                        // 1
        wait 3                          // 3: a 1-bit high for 7 cycles = 875 ns (T1H)
        data = 0                        // 1
        wait 1                          // 1
    }                                   // 10 cycles a bit, either value
}

async fn main() {
    var strip = ws2812.load(data = GP16).start()
    loop { await strip.tx.push(0x00FF00 << 8) }
}
```

A program is an item (top level of a module, `pub` allowed). Its braces
hold **header lines** first, then the **body**. The compiler parses the
header lines (§2) and types the handle (§4); the body stays tokens until
the comptime pass hands them to `std.program.parse` (§5–§8).

## 2. Parsing (`src/parse.c`)

`program NAME {`, then header lines, each ended by a line break or `;`:

| line | node | slots |
|---|---|---|
| `clock EXPR` | `PROG_CLOCK` | `freq`: the expression |
| `balanced` | `PROG_FLAG` (name `balanced`) | — |
| `in\|out\|inout NAME: N pin` / `pins` | `PROG_PINS` (name; aux: the direction word) | `count`: the INT |
| `in\|out NAME: TYPE [shift left\|right [N]]` | `PROG_STREAM` (name; aux: the direction word) | `type`, `shift` (an IDENT `left`/`right`), `bits` (the INT) |

A line is a header line when it starts with `clock` followed by a number,
a name or `(`; with `balanced` alone; or with `in`, `out` or `inout`, a
name and `:`. The first line that is none of these starts the body (so a
body may assign a pin named `clock` or `out`). A malformed header line is
one error, and parsing goes on at the next line.

The body is every token from there to the program's closing brace. Its
brackets must nest: a `)`, `]` or `}` that does not close the innermost
open bracket is an error naming that bracket and its position (`'}' does
not close the '(' at 7:16`), and the scan goes on to the program's end (a
`}` closes the innermost `{`). Each open bracket counts one level against
`MAX_DEPTH` (200, with the levels around the program), `nesting is too
deep` past it. `'{' is never closed` at the program's brace if the file
ends first.

The PROGRAM node keeps the whole braced range as tokens (`toks`, `ntoks`,
braces and header lines included) and the name's span in `aux` and `nsp`;
`gyr parse --ast` prints the tokens as an opaque block does, then the
header nodes. module.c declares it as a `DK_PROGRAM` item.

**Printing and `gyr fmt`.** A program is printed verbatim: `program`,
its name, and the source from its opening to its closing brace, header
lines, body and comments as written. The formatter lays out what is around
a program and never inside it (`test/format/program.gyr`). The tree of the
printed text is the tree of the source, so the round trip holds.

`program` is a keyword; `use std.program.{...}` and `use std.program as
seq` name the library module anyway (the parser accepts `program` as a
segment of a `use` path, as it does `core` and `self`).

## 3. The header lines (`src/check.c`, `program_header`)

- `clock`: at most one (`a program has one clock line`, a note at the
  first); its expression is a `Frequency` (`8.mhz()`, a constant), which
  the comptime pass evaluates: 1 Hz to 4 294 967 295 Hz. Without a clock
  line a body can wait in cycles only (§7.4).
- pin groups: 1 to `PROG_MAX_GROUP` (32) pins, consecutive from the pin
  `load()` is given; `in` pins are read by the body, `out` pins driven,
  `inout` both. At most `PROG_MAX_PINS` (8) groups.
- streams: a FIFO between the CPU and the program. `in` carries words
  from the CPU to the program (the body reads it with `next()`), `out`
  from the program to the CPU (`push()`). The word is `u8`, `u16` or
  `u32` (`a stream carries u8, u16 or u32, not i16`); `inout` is refused
  for a stream. `shift left|right N`: the direction bits leave (or
  enter) the word and how many of its bits are used, 1 to the width (`a
  u8 stream shifts 1 to 8 bits`). The defaults are `shift right` and the
  whole width. At most `PROG_MAX_STREAMS` (4) streams.
- names are unique within the header (the resolver's `duplicate
  definition`).

## 4. The handle (`src/check.c`)

A program's name is a value of type `program NAME` (TY_OPAQUE, decl the
program, `PT_DECL`). Its methods, and those of what they return, are the
whole surface the engines implement (tasks 39, 40, 42):

| receiver | method | type |
|---|---|---|
| `program P` | `load(GROUP = pin, ...)` | `Program<P, Loaded>` |
| `Program<P, Loaded>` | `start()` | `Program<P, Running>` |
| | `set_clock(f: Frequency)` | `()` |
| `Program<P, Running>` | `stop()` | `Program<P, Loaded>` |
| | `restart()`, `set_clock(f)` | `()` |
| | `irq(n: u8)` | `Future<()>`: completes when the body raises irq n |
| either handle | `irq_set(n: u8)`, `irq_clear(n: u8)` | `()`: raises / clears flag n from the CPU |
| either handle | `.NAME` (a stream) | `Fifo<T>`, T the stream's word |
| `Fifo<T>` of an `in` stream | `push(v: T)` / `try_push(v: T)` | `Future<()>` / `bool` |
| `Fifo<T>` of an `out` stream | `pop()` / `try_pop()` | `Future<T>` / `Option<T>` |

A flag is 0 to 7, as in the body (§7.5); a constant past 7 given to
`irq`, `irq_set` or `irq_clear` is `a program has flags 0 to 7 (irq N in
its body), not 8` (`test/types/err_program_flag.gyr`). doc.pdf's handle
has `irq(n).await`, the CPU waiting for the body; `irq_set` and
`irq_clear` are its other half, the CPU raising and clearing a flag, the
body's `irq set N` and `irq clear N` from the CPU side (on PIO the
writes to `IRQ_FORCE` and `IRQ`): a body at `wait irq N` goes on when
the CPU raises N, one at `irq wait N` when the CPU clears it.

`load` takes every pin group of the header by name, each once, each a
`Pin` (a struct named `Pin`: the manifest's): `load takes the pins by
name, as in load(data = PIN)`, `program 'P' has no pin group 'x'; its
pins are 'data'`, `load needs pin group 'mosi' of program 'spi'`. A pin
group named as a field is `'data' is a pin group of program 'ws2812', not
a stream`; a method the state does not have names the ones it has
(`Program<ws2812, Loaded> has no method 'stop'; its methods are start,
set_clock`). Types print as `program ws2812`, `Program<ws2812,
Running>`, `Fifo<u32>`.

**The handle as a type.** `Program<P, Loaded>` and `Program<P,
Running>` are written as they print, so a struct can keep a handle and a
function can give or take one (the ws2812 driver's `Strip { prog:
Program<ws2812, Running> }`, docs/drivers.md §9): `Program`, `Loaded` and
`Running` are built-in names (a declaration of the same name shadows
them), P names a program declaration (a module's: `Program<m.P, …>`), and
the state is one of the two words. Refused: `'Program' needs a program
and its state, as in Program<P, Running>` (bare, or with another number
of arguments), `'Plain' is not a program`, `a program's handle is Loaded
or Running` (`test/types/err_program_not.gyr`, `err_program_state.gyr`;
`ok_program_type.gyr`, `ok_program_type_ref.gyr`). A handle kept in a struct
is a field of size 0; its methods are lowered as any handle's, the
receiver's expression evaluated first. `Fifo<T>` is not nameable: a
stream is reached through its handle.

The IR has no code of its own for a handle: each method is a call of the
program's engine's runtime (§14). A handle carries nothing at run time
(its type has size 0): the engine knows the program's place at compile
time. `load` claims the pins it is given (§14.1). A part whose CAPS has no
`programs` runs a loaded program on the cpu engine (§10.2, §17); a
program that is never loaded needs no engine.

## 5. The comptime pass (`src/program.c`)

The driver loads `std.program` (std/program/) as if imported when a
loaded module has a program block (`program_any`); a program without one
loads nothing more and checks as fast as before. At the end of
`comptime_run` (after the constants and comptime expressions, when they
reported nothing), `program_bodies` takes each program of each module in
order, as one comptime evaluation with the project's budgets:

1. **Header** — a `std.program.Header` value: the name and its span,
   `clock` (Hz, the clock expression evaluated here; 0 without one),
   `balanced`, `pins: [Pins; ..8]` (name, `Dir`, count, span) and
   `streams: [Stream; ..4]` (name, `Dir`, `width` of the word, `count` of
   bits used, `Shift`, span), in header order. Fields are found by name,
   so the library may add fields after these.
2. **Tokens** — a `[Token]` of the body, from its first token after the
   header lines to the closing brace, newlines included, then one `End`
   token at the closing brace. A `Token` is `kind` (`Newline`, `Ident`,
   `Keyword` — every Gyr keyword, `Int`, `Qty`, `Literal` — any other
   literal, `Punct`, `End`), `text` (its source text, at most
   `PROG_TEXT_MAX` = 32 bytes: a longer name is an error naming the limit,
   other tokens are cut), `value` (an `Int`'s value), `unit` and `sp`.
   `INT . unit ( )` and `DECIMAL . unit ( )` with a unit method of the
   language (`375.ns()`, `1.5.us()`, `4.cycles()`, `8.mhz()`) are folded
   into one `Qty` token whose value is in the unit's base (ns, Hz, mV,
   cycles; `ct_quantity`, the interpreter's own table) and whose `unit`
   is `Duration`, `Frequency`, `Voltage` or `Cycles`. At most
   `PROG_MAX_TOKENS` (2048) tokens. A `Span` is `file, start, end` (what
   errors use) and `line, col` (what dumps print).
3. `std.program.parse(&header, &tokens) -> Body`. Its result is kept on
   the PROGRAM node (`node->val`), the header on the program's decl
   (`decl->val`), both in the program's arena: the engines' input (§10).
4. With `--programs`, `std.program.dump(&header, &body, &mut text)` and
   the text printed (§6).

A program whose parse reported an error keeps no value; the next program
is still parsed (errors are collected per program). The types and
functions the pass needs (`Header`, `Pins`, `Stream`, `Token`, `Span`,
`Kind`, `Unit`, `Dir`, `Shift`, `parse`, `dump`) must exist in
std.program with these names; a missing one is an error at the program
naming it. Without one (no standard library, or one without std/program):
`program bodies are parsed by std.program, which no standard library
loaded here has`.

## 6. `gyr check --programs`

For each program, after every check passed: its header as the type
checker saw it (C), then `std.program.dump`'s text of the body:

```
program ws2812 @4:9
  clock 8000000 Hz
  out data: 1 pin
  in tx: u32 shift left 24
       10  @8:5     loop (forever: an iteration)
        1  @9:9       let b = tx.next(1)
        1  @10:9      data = 1
        2  @11:9      wait 2
        1  @12:9      data = b
        3  @13:9      wait 3
        1  @14:9      data = 0
        1  @15:9      wait 1
       10  total
```

The first line is the program's name and position; then one line per
header line (`clock N Hz`, `balanced`, `DIR NAME: N pin[s]`, `DIR NAME:
TYPE shift left|right N`). Each body line is `CYCLES  @LINE:COL
STATEMENT`: the cycles right-aligned in 9 columns (`3`; `2..5` for a
range; `1..` with no upper bound), the statement's position padded to 9,
the statement indented two spaces a level, with its defaults written out
(`tx.next(1)`, `rx.push(miso, 1)`, `irq set 2`, a compound assignment as
`y = y >> 2`, a wait written as a duration as `wait 3 (375 ns)`). An `if`
is followed by its branch, an `else` line at the indent and the other
branch. The last line is the body's total (§8). Program names of modules
other than the root's are prefixed with the module's name. With an engine
for the program (§10.2: `--target rp2040`), the engine's own lines follow
(the PIO engine's: §12.5). The golden cases are `test/program/*.gyr` and
`test/program/pio/*.gyr`.

## 7. The sequence grammar (`std/program/parse.gyr`)

A body is statements, separated by line breaks or `;`, or exactly one
`asm { … }` (§9). Statements:

| statement | AST (`S`) | cycles |
|---|---|---|
| `let NAME = e` | `Let(var, e)` | 1 |
| `NAME = e`, `NAME op= e` (`+ - & \| ^ << >>`) | `Set(Place, e)`; `x op= e` is `x = x op e` | 1 |
| `STREAM.push(e)`, `STREAM.push(e, n)` | `Push(stream, e, bits)` | 1 |
| `wait N`, `wait N.cycles()` | `Wait(N, 0)` | N |
| `wait 375.ns()` (any duration) | `Wait(cycles, ns)` | the cycles |
| `wait PIN == 0\|1`, `!= 0\|1`, `wait PIN`, `wait !PIN` | `WaitPin(group, level)` | 1 or more |
| `wait irq N` | `WaitIrq(N)` | 1 or more |
| `irq N`, `irq set N`, `irq clear N`, `irq wait N` | `Irq(op, N)` | 1 (`wait`: 1 or more) |
| `loop { … }` | `Loop(block)` | one iteration |
| `loop N { … }` | `Repeat(N, block)` | 1 + N × (block + 1) |
| `if e { … } [else { … } \| else if …]` | `If(e, then, else)` | 2 + the branch taken |

Expressions, lowest precedence first: `== !=` (not chained), then `| ^
&`, then `<< >>`, then `+ -` (left to right), then the unary `! ~ -`,
then a literal (an `Int` of 32 bits, `true` = 1, `false` = 0), a
variable, a pin group (a read), `STREAM.next()` / `STREAM.next(n)` (the
next n bits of an `in` stream, 1 by default), or `( e )`. An expression
the engine cannot compute (PIO has no adder) is the engine's error, not
the grammar's.

### 7.1 Names

A name is a variable in scope (innermost first), then a pin group, then a
stream of the header. A `let` declares a variable to the end of its block;
it cannot reuse a live variable or a header name. Rules, each an error at
the name: an unknown name (`unknown name 'levle': not a pin group, a
stream or a variable of program 'p'`); writing an `in` pin group;
reading an `out` one (`make it 'inout' to read it`); `push` on an `in`
stream, `next` of an `out` one; a stream used as a value or a target.
A variable's `bits` is its value's width: `next(n)` n, a pin group its
count, a variable its bits, anything else 32; `push(e)` pushes that many
bits (at most the stream's width) unless `n` is given (1 to the width).

### 7.2 Blocks and loops

A forever `loop` never ends: a statement after it in the same block is
`nothing after a loop without a count runs: it never ends`. A loop's body
takes at least one statement (`this loop has an empty body`). A count is
an integer literal, 1 to 2 147 483 647.

### 7.3 Waits

`wait 0` and waits past 4 294 967 294 cycles are refused. A wait on a pin
level watches a group of one pin (`'bus' has 4`). A wait whose argument
is none of the forms is `a wait takes cycles (wait 3), a duration (wait
375.ns()), a pin level (wait clk == 1) or 'irq N'`.

### 7.4 Durations

A `Duration` becomes cycles at the header's clock: ns × Hz / 10⁹, which
must be a whole number (`100 ns is not a whole number of cycles at the
program's clock of 8000000 Hz (0.80 cycles)`; the fraction to two
places); without a clock line it is `wait 375.ns() needs the program's
clock: add a line 'clock 8.mhz()'`. A `Frequency` or `Voltage` is
refused, naming it (`a wait takes cycles or a duration, not a frequency:
'4.mhz()'`); at most 1000 s. A quantity anywhere but after `wait` is not
a value.

### 7.5 irq

`irq N` sets flag N (0 to 7); `irq clear N` clears it; `irq wait N` sets
it and waits until it is cleared (by the CPU: the handle's `irq(n)` or
`irq_clear(n)`, §4); `wait irq N` waits until flag N is set (by another
program, or the CPU's `irq_set(n)`), and clears it.

## 8. Cycles and `balanced`

Every statement carries `cycles` (fewest) and `max` (most; `UNBOUNDED`,
0xFFFF_FFFF, when a pin or irq wait has no bound), from the table of §7.
A block's cost is the sum of its statements'; a forever loop counts one
iteration (its own line shows that iteration), so the body's total
(`Body.cycles`, `Body.max`, the dump's `total`) is the top block once
through. Additions saturate at `UNBOUNDED`. Stream statements cost their
one cycle when the FIFO is ready; a stall on an empty or full FIFO is
outside the count (the WS2812's reset is such a stall).

The WS2812 body: `let` 1, `data = 1` 1, `wait 2` 2, `data = b` 1, `wait
3` 3, `data = 0` 1, `wait 1` 1 = 10 cycles an iteration, 1.25 µs at 8
MHz; a 0 bit is high 3 cycles (375 ns), a 1 bit 7 (875 ns), the
concept's numbers (`test/program/ws2812.gyr`).

An `if` costs two cycles of its own: one tests, one joins the branches.
That is what a state machine pays (§11.4: the jump, and the jump past the
taken branch, which the other branch matches with a cycle of delay), as a
counted loop pays one a pass for its jump back; task 38's model had one,
which no PIO lowering can meet for both branches, so task 39 changed it.

A program with the header line `balanced` refuses an `if` whose branches
do not take one fixed, equal number of cycles, at the `if`, naming both
counts: `unbalanced branches in balanced program 'p': the 'if' branch
takes 3 cycles, the 'else' branch 2 cycles`; a missing `else` is `and
there is no 'else' branch (0 cycles)`; a branch with a pin wait takes `2
or more cycles`. The branch counts are the branches' own; the `if`'s cycle
is common to both. An `else if` is an `if` in the else branch, checked on
its own and counted as that branch. Without `balanced`, branches may
differ and the `if`'s cost is a range (`2..3` for `if btn { led = 0 }`).

## 9. The AST (what the engines read)

`std.program` (all `pub`, all data; every function `#[comptime]`):

```
pub struct Block { pub first: u16, pub len: u16 }     // kids[first .. first + len]
pub enum Un { Not, Inv, Neg }
pub enum Bin { Add, Sub, And, Or, Xor, Shl, Shr, Eq, Ne }
pub enum E { Int(u32), Var(u8), Pin(u8), Next(u8, u8), Unary(Un, u16), Binary(Bin, u16, u16) }
pub struct Expr { pub e: E, pub sp: Span }
pub enum Place { Var(u8), Pins(u8) }
pub enum IrqOp { Set, Clear, Wait }
pub enum S {
    Let(u8, u16), Set(Place, u16), Push(u8, u16, u8), Wait(u32, u64),
    WaitPin(u8, bool), WaitIrq(u8), Irq(IrqOp, u8),
    Loop(Block), Repeat(u32, Block), If(u16, Block, Block), Asm(u16, u16),
}
pub struct Stmt { pub s: S, pub sp: Span, pub cycles: u32, pub max: u32 }
pub struct Var { pub name: [u8; ..32], pub sp: Span, pub bits: u8 }
pub struct Body {
    pub stmts: [Stmt; ..MAX_STMTS], pub exprs: [Expr; ..MAX_EXPRS],
    pub kids: [u16; ..MAX_STMTS], pub vars: [Var; ..MAX_VARS],
    pub top: Block, pub cycles: u32, pub max: u32,
}
```

Indices: an `E.Var`/`Place.Var`/`S.Let` variable indexes `vars`; a pin
group `Header.pins`; a stream `Header.streams`; an expression `exprs`; a
statement `stmts`. Children come before their parent in `stmts`; a
block's statements are contiguous in `kids`. `If`'s else block has `len`
0 when there is none. `Asm(first, len)` is the `asm { … }` escape hatch:
the tokens `first .. first + len` of the `[Token]` the body was parsed
from (between its braces, newlines included), its cost `0..` (the
engine's). `parse` only finds the block; the raw grammar (pioasm, RMT
symbols) is the engine's, read from those tokens (§10). The cost helpers
`plus`, `times`, `block_cost` and `put_cost`, and `error_at`, `Msg` and
friends (token.gyr), are there for the engines too.

Limits, each an error at the token that crosses it, naming the limit:
`MAX_STMTS` = 256 statements, `MAX_EXPRS` = 256 expressions, `MAX_VARS`
= 8 variables, `MAX_NEST` = 16 blocks and parentheses open at once (so
the parser's recursion is bounded well inside the interpreter's 200
calls). The interpreter's own budgets (steps, memory) hold as for any
evaluation.

**Errors** come from `error_at(sp, msg)` / `error_note(sp, msg, at,
note)`, comptime built-ins (docs/comptime.md §7): the error is at the
user's token, with no note pointing into the library, so `gyr check`
and `gyr lsp` show it at the body's line and column
(`test/lsp/program.lsp`). The first error ends that program's parse.

## 10. Engines

An engine is a module of the standard library, `hal.engines.NAME` in
`std/hal/engines/NAME/` (doc.pdf's `engines/pio.gyr` is the directory
`pio/`, because a module is a directory, as `hal/gpio/gpio.gyr` is
`hal.gpio`: two engines in one directory would share their names). The
compiler knows an engine only by the names below, so adding one changes
no C.

### 10.1 What an engine provides

| name | kind | the compiler calls it |
|---|---|---|
| `Image` | struct of fixed layout | `lower`'s result: kept per program, the flash constant `P.image` |
| `#[comptime] lower(h: &Header, b: &Body, toks: &[Token]) -> Image` | fn | right after `parse`, in the same evaluation, with the same three values |
| `Use { name: [u8; ..32], sp: Span, block: u8, img: Image }` | struct | one per loaded program: its name, span, `[program.NAME] block` (0xFF: any) and Image |
| `#[comptime] assign(uses: &[Use]) -> [P; ..N]` | fn | once per engine over its loaded programs, in declaration order; `P` has `block`, `machine` and `offset` (u8 fields found by name) |
| `#[comptime] dump(h: &Header, img: &Image, at: &P, out: &mut std.program.Text)` | fn | `gyr check --programs`, after std.program's dump (`at.block` 0xFF: not loaded); or `dump(h, b, img, at, out)` with the body (§17.7) |
| runtime fns, value generics `<B, M, O>` | fns | the handle's methods (§14): B, M, O are the program's `block`, `machine`, `offset` |
| `NAME_block`, value generics `<B, M, O>` | fns, optional | `.block()` of a wait (`push`, `pop_uN`, `irq`): the plain form that spins, instead of the async fn and its future (§14.2) |
| `wantedN()` | plain fn, optional | before each wait of a program on block N (§14.2): what binds the block's interrupt handler |
| `#[comptime] contract(h, b, toks) -> Contract` | fn, optional | after `lower`: a cycle contract the compiler counts again (§17.3) |
| `#[comptime] check_call(h: &Header, img: &Image, call: &Call)` | fn, optional | at every call of a handle's method on a placed program, after `assign` (`Call`: `method: [u8; ..16]`, `sp`, found by name): refuses with `fail` what the engine cannot do there (the cpu engine's `set_clock` on a burst, §17.11.7) |

A missing one is an error at the program naming it (`engine 'pio' … has
no fn lower(…)`). `lower` and `assign` report what they refuse with
`error_at` / `error_note` at the user's tokens; the first error ends that
program (lower) or the placing (assign).

### 10.2 Which engine

A program's engine is the device's `CAPS.programs` (docs/manifest.md
§17: `"pio"` on the RP2040), or `cpu` when that is `""` (the AVR parts:
every part has the cpu engine, §17.1), unless gyr.toml says otherwise:

```
[program.ws2812]
engine = "cpu"      # task 40's; any hal.engines.NAME
block = 0           # pin the program to the engine's block 0 (§12.4)
```

`[program.NAME]` takes `engine` (a string) and `block` (a number); another
key, a value of the wrong kind, a table for a program the source does not
declare, or an engine the standard library does not have
(`std/hal/engines/NAME`) is an error at gyr.toml (`ct_toml_programs`,
comptime_io.c, `test/program/pio/toml/`). The driver loads
`hal.engines.E` for the device's engine (`cpu` on a part without one) and
every engine of gyr.toml the part has (`cpu`, or its CAPS.programs)
before resolving (`program_engines_load`, reading CAPS from the device
module's syntax as `device_ptr_size` reads DEVICE), so an engine's code
is checked only on a part that may use it. An engine other than `cpu` that the part's CAPS.programs does not name is
refused at gyr.toml, naming the capability: `program 'ws2812' asks for
engine 'pio', which needs the capability programs = "pio": the
atmega328p's CAPS has no 'programs'; 'cpu', which every part has, runs it`
(`test/program/cpu/pio_avr/`; on the RP2040 an unknown engine is `… asks
for engine 'rmt'; the rp2040 has 'pio' (its CAPS.programs) and 'cpu'`). A
program that is loaded (§12.4) but has no engine — only with a standard
library without `hal.engines.cpu`, or with no device at all (the type
checker's tests) — is an error at its `load`; one that is never loaded is
parsed and dumped, and needs none.

### 10.3 The pass (`program_bodies`)

1. The table (`struct prog_table` on `p->progs`): every program in
   module and declaration order, its engine and `[program.NAME] block`.
2. The load calls (`P.load(...)` anywhere in the program's bodies): a
   program loaded at two places is an error (`program 'p' is loaded
   twice: it runs on one state machine …`, a note at the first). The fn
   whose body holds a load (a driver's `driver`, docs/drivers.md §9) is
   kept with it, and its calls are found (`caller_walk`): a second call is
   an error, since the program it loads runs on one state machine
   (`'ws2812.driver' loads program 'ws2812', which runs on one state
   machine, so a program calls it once`, a note at the first). A load in
   a library's fn that nothing calls is no load: the program is not
   loaded (a driver the program does not use).
3. Each program: parse (§5), then its engine's `lower`; the Image kept
   on the table entry. A program of a library module (not the root's)
   that is not loaded is parsed but not lowered, unless `--programs` dumps
   it: it needs no engine, as a library's function never called needs no
   code — so `use ws2812` builds on a part whose engine would refuse the
   body, until the program calls `ws2812.driver`. The root module's
   programs are lowered loaded or not, as before. When a library's
   program is refused by its engine (the cpu engine's too slow), a note
   points at the call in another module of the fn that loads it:
   `program 'ws2812' is loaded by 'ws2812.driver', called here`.
4. Each engine's `assign` over its loaded programs; the places onto the
   table.
5. Each call of a handle's method (`h.set_clock(f)`, `h.irq_set(n)`, …,
   found by its receiver's type, `call_walk`) to its engine's
   `check_call`, when the engine has one.
6. With `--programs`, each program's dump (§6, then the engine's, §12.5).

### 10.4 What the IR gets

`program_use(p, decl)` gives a program's entry: engine module, Image,
place. ir_lower.c makes the Image a flash static named `P.image` (in a
module other than the root's `M.P.image`) the first time a handle call
needs it, and lowers each method to a call of the engine's runtime
function of that name, the instance `<block, machine, offset>`, with the
static's address first (§14). gyr size lists the static with the other
flash data and, after the table, one line per placed program (§12.6).

## 11. The PIO lowering (`std/hal/engines/pio/seq.gyr`)

Every statement of the sequence grammar becomes one instruction and its
cycle; nothing is reordered. The lowered program's timing is the cost
model's (§7, §8), cycle for cycle, which the runs of §15 measure.

### 11.1 Pin groups

Before any word, the body's pin writes decide how each group is driven
(`roles`):

- the group written with a **computed** value (a variable, `~` of one, a
  stream's bits) is the OUT group: `MOV PINS, src` and `OUT PINS, n`
  (OUT_BASE/OUT_COUNT). Two such groups: `program 'two' writes computed
  values to two pin groups, 'a' and 'b'`.
- constants: to the OUT group, 0 and all ones are `MOV PINS, NULL` and
  `MOV PINS, ~NULL`; every other constant-written group (and the OUT group
  when it gets another constant) needs SET (at most 5 pins) or side-set
  (at most 4, optional: one enable bit). The first such group in header
  order gets SET, the second side-set (swapped when only the first fits
  side-set's 4); a third is an error, as is SET past 5 pins.
- side-set takes `pins + 1` bits of the delay field, so the most delay is
  `2^(5 − bits) − 1` (7 with a 1-pin side-set group, else 31).
- the group `push` reads is the input group (IN_BASE; else the first
  group a wait reads): `IN PINS, n` and `WAIT PIN 0`. A wait on another
  group is `WAIT GPIO 0`, given the group's pin at load (at most 4 such
  words). Pushes from two groups are an error.
- the 1-pin group an `if` tests is EXECCTRL.JMP_PIN; two such groups are
  an error.

So the concept's WS2812 body uses no side-set at all: `data` is the OUT
group (`data = b`), and its constants 1 and 0 are `MOV PINS, ~NULL` and
`MOV PINS, NULL`.

### 11.2 Statements

| statement | instruction(s) |
|---|---|
| `let v = e`, `v = e` | e into v's register: `SET r, c` (c ≤ 31), `MOV r, ~NULL` (all ones), `MOV r, p` (another constant: a preset register, §11.3), `MOV r, x`, `MOV r, ~x`, `OUT r, n` (`s.next(n)`) |
| `v -= 1` | `JMP r--, next` |
| `G = e` | `SET PINS, c` / `NOP SIDE c` / `MOV PINS, NULL|~NULL` (§11.1), `MOV PINS, x`, `MOV PINS, ~x`, `OUT PINS, n` |
| `s.push(e, n)` | `IN PINS|x|y|NULL|p, n` (a constant other than 0 from a preset register) |
| `wait N` | delay (§11.5) |
| `wait PIN == l` | `WAIT l PIN 0` (input group) or `WAIT l GPIO 0` (another) |
| `wait irq n` | `WAIT 1 IRQ n` |
| `irq set|clear|wait n` | `IRQ NOWAIT|CLEAR|WAIT n` |
| `loop N { B }` | `SET r, N − 1` (or `MOV r, p` past 31), B, `JMP r--, B` |
| `loop { B }` | wrap (§11.4) |
| `if c { T } else { E }` | §11.4 |

Anything else is refused at the expression: `the PIO engine cannot
compute this in one cycle: an instruction moves a variable (x = y),
inverts it (~y), takes a stream's next bits or sets 0 to 31; it has no
adder and no shifter`. A pin group is never read into a variable (`MOV
r, PINS` reads 32 pins from IN_BASE): push it, wait on it or test it.

### 11.3 Scratch registers

X and Y hold, in this order of claim: **presets** — constants no
instruction holds (a push of 5, a loop of 100, `x = 1000`, the 3 of `if x
== 3`), Y first, set once at load by the runtime and never written by the
program; **variables**, from their `let` to the end of their block;
**counters** of counted loops, for the loop; and **delay loops** (§11.5),
only in a register free at that point. More than two at once is an error
at the statement naming what X and Y hold (`program 'regs' needs a third
scratch register here; the PIO engine has two: X 'a', Y 'b'`).

### 11.4 Control flow

- **forever loop**: the first one whose body does not itself end in a
  forever loop is the wrap: `wrap_target` its first word, `wrap` its last,
  free. Another (in an if's branches) needs `JMP head`, whose cycle comes
  out of the delay a wait put on its body's last word; with none, `program
  'loops' has a second forever loop; …`. A body that does not end in a
  forever loop runs once and then stays on `JMP self`.
- **if**: `JMP cond, T`; the branch the jump does not take; `JMP END`
  (its join cycle); `T:` the taken branch and its join cycle, a delay of 1
  on its last word when that ran once and has room, else a `NOP`. As a
  forever loop's last statement END is the loop's head; in the wrapping
  loop the taken branch then falls into the wrap, in another it ends with
  `JMP head`. Both paths take the cost model's `2 + branch`.
- **conditions**: a pin (`if clk`, `!clk`, `clk == 0|1`, `!= 0|1`: `JMP
  PIN`, taken when high), a variable against 0 (`if x`, `!x`, `x == 0`,
  `x != 0`: `JMP !X|!Y`, taken when zero), two variables or a variable and
  a constant (`x == y`, `x != 3`: `JMP X!=Y`). Others are refused.

### 11.5 Waits

`wait N` lengthens the delay of the instruction before it when that is a
simple statement's in the same block (it runs once: never a loop's jump,
never the first word of a block); what does not fit goes on `NOP`s
(`mov y, y`) of up to `dmax + 1` cycles, or, when that would take more
than two, on a delay loop of a free register, `set r, q − 1 [d0]` and
`jmp r--, self [d1]`, `(1 + d0) + q × (1 + d1)` cycles exactly, q ≤ 32,
the rest again by nops or loops. `steps` (`test/program/pio/lower.gyr`):
`wait 40` after a set with 7 of room is 7 + `set x, 3` + 4 × `jmp x--
[7]`.

## 12. The Image and the configuration (`pio.gyr`)

### 12.1 The Image

```
pub struct Image {
    words: [u16; 32], len: u8,          // program-relative: a jump's target from 0
    wrap_target: u8, wrap: u8, origin: u8,   // origin 0xFF: anywhere
    side_bits: u8, side_opt: bool, side_pindirs: bool,
    clkdiv: u32, execctrl: u32, shiftctrl: u32, pinctrl: u32,   // bases and offsets 0
    out_group, set_group, side_group, in_group, jmp_group: u8,  // 0xFF: none
    drive: u8, counts: [u8; 8],         // groups that are outputs, pins per group
    gpio: [u16; 4], ngpio: u8,          // WAIT GPIO words: index | group << 8
    preset: u8, x: u32, y: u32,         // bit 0: X = x at load, bit 1: Y = y
    adj: [u8; 4],                       // a stream's shift of the CPU's word
    cycles: u32,                        // the body's, for the dump
}
```

128 bytes of flash per loaded program, the constant `P.image`. Pins are
not in it: `load(GROUP = pin)` gives them, so the same Image serves any
pins.

### 12.2 CLKDIV

The machine clock from the header's `clock` and clk_sys (`DEVICE.clock`,
what the startup's clock_init runs): divisor `round(clk_sys × 256 /
clock)` in 16.8 (INT 0 is 65536). Refused: a clock above clk_sys or below
clk_sys / 65536 (`… is outside what a PIO state machine's divider makes
from clk_sys (125000000 Hz): 1907 Hz to 125000000 Hz`), and one the
divisor misses by more than 0.1 % (`… the nearest is 89887640 Hz (divisor
1 + 100/256)`). 8 MHz from 125 MHz is 15 + 160/256 exactly; 921.6 kHz is
135 + 162/256, 5 ppm off. No clock line: divisor 1.

### 12.3 SHIFTCTRL and the streams

An `in` stream (CPU to program) is the OSR: AUTOPULL at its bit count
(PULL_THRESH, 32 as 0), OUT_SHIFTDIR its shift (left 0, right 1); an `out`
stream the ISR with AUTOPUSH and IN_SHIFTDIR. One FIFO each way (two `in`
or two `out` streams are an error); a program with only one direction
joins the FIFOs (FJOIN_TX or FJOIN_RX: 8 deep). The CPU's words: an `in`
stream that shifts left starts at its word's top bit, so `push(v)` writes
`v << (32 − width)` (`adj`; the concept's u32 WS2812 word is used as it
is, its 24 bits already at the top); an `out` stream that shifts right
ends at the top, so `pop()` gives `RXF >> (32 − count)`.

### 12.4 Budgeting (`assign.gyr`)

Every loaded program needs a state machine and `len` instruction slots
of one block. The blocks are the manifest's BLOCKS of model `"pio"`, as
many as its `PIO_BLOCKS` says the runtime drives (two on the RP2040,
three on the RP2350, §14.5), each with `SLOTS` = 32 slots and `MACHINES` = 4 machines
(pio.gyr's constants: the PIO architecture). Programs are placed in
declaration order, first fit: a program whose words (and origin) equal a
placed one's shares its slots and needs only a machine on that block;
else the lowest block (the pinned one, with `[program.NAME] block`) with
a free machine and `len` free slots, at the lowest such slot (or at its
`.origin`). One that fits nowhere is refused at its name, saying what each
candidate block holds, with a note at the first program placed there:

```
program 'b' needs 20 instruction slots and a state machine of the PIO
engine: PIO0 has 12 of 32 slots free ('a' takes 0..19)
program 'e' needs 2 instruction slots and a state machine of the PIO
engine: PIO1's 4 state machines run 'a', 'b', 'c', 'd'
```

A body over 32 words is refused by `lower` already, at the program's
name: `program 'big' lowers to 33 instructions on the PIO engine: a PIO
block has 32 instruction slots, shared by its 4 state machines`. A
program has one machine, so it is loaded at one place (§10.3); to run a
body twice, declare it twice: the copies share their slots.

### 12.5 The dump

Under std.program's lines, `gyr check --programs` prints:

```
  pio: 4 instructions, wrap 0..3[, origin N][, side-set N[ opt][ pindirs]]
     0  6021  out x, 1
     1  a20b  mov pins, ~null [2]
     ...                                    (`    ; wrap_target`, `    ; wrap` where they are not the ends)
  CLKDIV    0x000fa000  15 + 160/256: 8000000 Hz from 125000000 Hz
  EXECCTRL  0x00003000  wrap 3 -> 0[, side_en][, side_pindir][, jmp_pin G]
  SHIFTCTRL 0x70060000  tx: autopull 24 left[ (word << N)], join tx
  PINCTRL   0x00100000  out G, set G, side-set G, in G
  load      G out, x = N, y = N, word K waits on G   (or `nothing`)
  placed    PIO0 machine 0, slots 0..3   (or `nowhere: the program is not loaded`)
```

Each word's text is the simulator's `pio_disasm` for it with the
side-set the `pio:` line states; `test_sim_pio` checks every word line
of every such golden against `pio_disasm` (`test/run.sh` passes it the
`.expected` files).

### 12.6 gyr size

After the function and static tables (the Image is the flash static
`@P.image`, 128 bytes), one line per placed program:

```
  slots  program
      4  ws2812: pio block 0, machine 0, slots 0..3
```

## 13. pioasm (`asm.gyr`)

`program NAME { asm { … } }` takes raw pioasm (the RP2040's), read from
the body's tokens by the engine (std.program only finds the block, §9).
The tokens are Gyr's, so `x--` is two minus signs and `::` two colons,
and a comment is `//` or `;` to the end of the line (whose text must
lex as Gyr: no lone apostrophe).

```
line        := [label] [directive | instruction] (newline | ';' comment)
label       := ['public'] NAME ':'
directive   := '.program' NAME | '.side_set' N ['opt'] ['pindirs'] | '.wrap_target'
             | '.wrap' | '.origin' N | '.define' ['public'] NAME value | '.word' value
instruction := op operands [side value] ['[' value ']']    (side and delay in either order)
op operands := 'nop'
             | 'jmp' [cond [',']] target          cond: !x x-- !y y-- x!=y pin !osre
             | 'wait' [0|1] (gpio|pin) [','] N | 'wait' [0|1] irq [','] N ['rel']
             | 'in' (pins|x|y|null|isr|osr) ',' 1..32
             | 'out' (pins|x|y|null|pindirs|pc|isr|exec) ',' 1..32
             | ('push' ['iffull'] | 'pull' ['ifempty']) ['block'|'noblock']
             | 'mov' dest ',' ['~'|'!'|'::'] src   dest: pins x y exec pc isr osr; src: pins x y null status isr osr
             | 'irq' ['set'|'nowait'|'wait'|'clear'] 0..7 ['rel']
             | 'set' (pins|x|y|pindirs) ',' 0..31
value       := integers, .define'd names, + - * / << >> & | ^, unary - ~, ( )
target      := a label, or a value 0..31
```

A wait's polarity is 1 when not given; `.side_set` comes before the first
instruction (at most 5 bits, 4 with `opt`); without `opt` every
instruction needs `side`; the delay is at most `2^(5 − side-set bits) −
1`. The pin groups are the header's: the first `out`/`inout` group is
OUT, SET (when it has at most 5 pins) and side-set; the first
`in`/`inout` group (else that one) IN and JMP_PIN. Streams configure
SHIFTCTRL as for any body (§12.3); the clock CLKDIV. Errors are at the
token (`test/program/pio/err_asm.gyr`): an unknown instruction or operand,
a value out of range, an undefined name or label, a name or label given
twice, `side` without `.side_set`, a missing `side`, text after an
instruction, more than 32 instructions.

**pico-sdk's ws2812.pio.** The plan's case: "the WS2812 body lowers to the
expected four instruction words (asserted against the words from the
pico-sdk's ws2812.pio, computed by hand into the test)". pico-sdk's
program (T1 = 2, T2 = 5, T3 = 3: 0x6221, 0x1123, 0x1400, 0xa442) holds a
0 bit high for T1 = 2 cycles, 250 ns at 8 MHz; the concept's body, and the
plan's own simulator gate (task 41: "375/875 ns highs at 8 MHz and 10
cycles per bit"), hold it 3 cycles, 375 ns. The two cannot be the same
words, so the case is split: pico-sdk's program, written verbatim through
`asm { }`, assembles to exactly its four words, worked out by hand in
`test/program/pio/asm.gyr`; the concept's body lowers to four words
(0x6021, 0xa20b, 0xa301, 0xa103: `out x, 1`, `mov pins, ~null [2]`, `mov
pins, x [3]`, `mov pins, null [1]`, `test/program/ws2812.gyr`) whose
timeline — 375 / 875 ns highs, 10 cycles a bit, the line low while the
FIFO is empty — `test/sim/pio/timing.sh` measures on a Gyr program that
loads it (`test/program/pio/ws2812_load.gyr`, §15). Task 41's hand-lowered
words (0x7021, 0xba42, 0xa301, 0xb142, docs/sim_pio.md §10) are the same
timeline with side-set where the engine uses `MOV PINS, NULL|~NULL`: the
engine chooses side-set only for a second constant-written group
(§11.1), which leaves the delay field whole.

## 14. The handle at run time (`hal.gyr`, `regs.gyr`)

Every method is a call of the engine's function of the same name (pop
and try_pop per word type: `pop_u8`, `try_pop_u16`, …), the instance for
the program's place, `<B, M, O>`, with `&P.image` first:

| method | runtime |
|---|---|
| `P.load(G = pin, …)` | `load<B, M, O>(img, pins: u32, more: u32)`: group g's pin (the Pin's `bit`; with a `port` letter, an AVR pin, the port's PINx I/O address × 8 + the bit, §17.4) in byte g of `pins` (g < 4) or of `more` |
| `start()`, `stop()` | `start`/`stop<B, M, O>(img)`: CTRL.SM_ENABLE's bit M |
| `restart()` | `restart<B, M, O>(img)`: SM_RESTART and CLKDIV_RESTART, then a forced `jmp O` |
| `set_clock(f)` | `set_clock<B, M, O>(img, f)`: CLKDIV as §12.2 computes it, at run time, clamped to the divider's range |
| `irq(n)` | `async irq<B, M, O>(img, n)`: until flag n is set, then clears it; a wait (§14.2) |
| `irq_set(n)`, `irq_clear(n)` | `irq_set` / `irq_clear<B, M, O>(img, n)`: `1 << n` to block B's `IRQ_FORCE` (the flag raised) / `IRQ` (write 1 to clear) |
| `tx.push(v)` / `try_push(v)` | `async push` / `try_push<B, M, O>(img, k, v)`: v (as u32) `<< adj[k]` into TXF M when not full, push waiting (§14.2); k the stream's index |
| `rx.pop()` / `try_pop()` | `async pop_uN` / `try_pop_uN<B, M, O>(img, k)`: RXF M `>> adj[k]` when not empty, pop waiting (§14.2) |

The value generics make each instance fold to its block's and machine's
registers (`regs.gyr`: written out by name, nested ifs on B and M, since
Gyr has no address arithmetic; IO bank function 6 + B gives a pin to
block B, the manifest's B-th `pio` block). The receiver's own calls run
first (`P.load(…).start()`); a handle value itself is never read.

### 14.1 load and the pins

`load` takes the block out of reset (RESETS: pio0|pio1; IO_BANK0 and
PADS_BANK0 through hal.gpio's `banks_on()`, docs/exec.md §13: a block
leaves reset in the module that uses it), stops the machine, copies the Image's words into INSTR_MEM
from slot O (a jump's target plus O, a WAIT GPIO word plus its group's
pin), sets SHIFTCTRL to its reset value, gives each driven group's pins
to the block (hal.gpio's `function(pin, 6 + B)`) and makes them
outputs, low (forced `set pins, 0` and `set
pindirs` with PINCTRL's SET_BASE at them, five pins at a time), sets X
and Y from the Image by forced `pull` and `mov x|y, osr`, writes CLKDIV,
EXECCTRL (wrap plus O, JMP_PIN), SHIFTCTRL and PINCTRL (the groups'
pins), and restarts the machine at O; `start` enables it. This is the
order of `test/sim/pio/ws2812.s`, pico-sdk's. On a part whose pads
start isolated (the manifest's `PAD_ISO`, the RP2350) a group the program
only reads gets its pads too, through `function(pin, 6 + B)` (input on,
the isolation off; an input reaches every function), or its pins would
read the latched reset level (`pio/sample4.run.sim`); `PAD_ISO` is false
on the RP2040, where that code folds away. A driven pin is low until
the body writes it (`line = 1` before uart_tx's loop is its idle line).
The words stay in the flash constant and are copied by a loop, so gyr
size shows them; the per-pin register writes are unrolled so that a
constant pin folds to one store.

**Claims.** `load` claims every pin it is given, as a `#[claim]` function
does (docs/manifest.md §7, `claim_call` in manifest.c): a pin must be a
constant or the caller's own `#[claim]` parameter, and a pin a loaded
program holds cannot be claimed again (`GPIO2 already claimed by `x``,
`test/program/pio/err_claim.gyr`). A group is its pin and the `count − 1`
after it in the same port, and each must be a pin of the part, a
constant of its manifest (`group_pins` in manifest.c): `pin group 'd'
of program 'bus' takes 4 pins from GPIO28, bits 28 to 31 of its port,
and bit 30 is no pin of the rp2350 (its manifest's pins are GPIO0 to
GPIO29)`, `bit 33 of port 0 is no pin of the rp2350 (…): program 'one'
cannot drive it` (`test/program/pio/err_pins.gyr`), and on AVR a group
that runs out of its port (`cpu/m328p/err_port.gyr`: three pins from
PB6). The RP2350's manifest describes the Pico 2's RP2350A, whose QFN-60
has bank 0's GPIO0 to GPIO29, all within a PIO block's 32 pins with
`GPIOBASE` 0, the reset value the runtime leaves; the RP2350B's GPIO30
to GPIO47 are no pins there, so a program never needs `GPIOBASE` 16
(docs/sim_pio.md §1: the simulator does not model it either).

### 14.2 The waits

`push`, `pop` and `irq` are async fns that suspend on the micro
executor's events (docs/exec.md §3, §13), as hal.uart's `read` does on
the RP2040. A wait tests its condition (TXF M not full, RXF M not
empty, flag n raised); while it fails it turns on its source in the
block's `IRQ0_INTE` — `SMm_TXNFULL`, `SMm_RXNEMPTY`, or `SMn` for flags
0 to 3 — with one store to the register's set alias (docs/thumb.md
§6.4), turns on `PIOB_IRQ_0` at the NVIC, and awaits
`exec.event.pending()`. The handler (`hal.engines.pio.irq0` / `irq1`,
`#[isr(PIO0_IRQ_0)]` / `PIO1_IRQ_0`) writes `IRQ0_INTE = 0`, since the
sources are levels that would keep interrupting, and calls
`event.wake()`: every task is polled and each tests its own FIFO or flag
again, so two tasks waiting on one block are woken together and the
one whose condition holds goes on (the micro executor has no per-event
waiter, docs/exec.md §5: one event may have several waiters). A source
that is already true when it is turned on interrupts at once, so no wake
is lost between the test and the store. Flags 4 to 7 do not reach the
system's interrupts; `irq(n)` spins on them.

**Binding the handler.** A library's handler is bound when a kept
function of its module is (docs/passes.md §2), but the runtime's
functions are instances, whose callees are reached only after the
handlers are bound. So the IR lowering of each async method calls the
engine's plain `wantedN()` for the program's block N first, when the
engine has one (`src/ir_lower.c`, `program_call`); PIO's `wanted0()`
calls `irq0.wanted()`, which does nothing: the call is what makes the
program use `hal.engines.pio.irq0`, and it is inlined away.

**`.block()`.** In plain code `h.tx.push(v).block()` (and `pop`, `irq`)
calls the engine's `push_block` (`pop_uN_block`, `irq_block`) instead:
a plain function that spins, as `.block()` does where no executor runs
(docs/exec.md §3.3), with no future, no `exec.event.spin()` and no
handler (`test/program/pio/ws2812_load.gyr`: 1172 bytes, as before the
waits). With `async fn main`, `await` it.

`test/sim/pio/timing.sh` runs `ws2812_async.gyr` (sixteen words awaited
from `async fn main`: from the tenth on the joined FIFO is full, and the
core sleeps in WFI until PIO0_IRQ_0, taken seven times) against
`ws2812_spin.gyr` (the same words offered by `try_push` in a loop): the
same 384 bits with no gap, each edge within 8 ns (one clk_sys cycle, the
divider's phase) of the other's, the async one asleep some 22 000 cycles
(180 µs) longer.

### 14.3 What the engine does not use, and why

- The RP2350's PIO additions — an `irq` to a neighbouring block (`irq
  prev|next N`), `mov` to and from the RX FIFO's entries (`mov rxfifo[y],
  isr`, `mov osr, rxfifo[n]`), `GPIOBASE` and the second set of
  `IRQ1_INTE` sources — have no form in the sequence grammar (§7): a flag
  is a program's own (0 to 7, §7.5), a stream is a FIFO, and a group's pins
  are within GPIO0 to GPIO29 (§14.1). A body has nothing that lowers to
  them, and the RP2040, which runs the same bodies, has none of them; a
  program wanting them writes them in `asm { }` (§13: pioasm parses them
  as the RP2040's assembler does, which refuses them) — so they wait for a
  grammar that has a use for them. That is the whole list: PIO2, the third
  block, runs programs (§14.5).

### 14.4 `dma_to` and `dma_from` (task 37)

doc.pdf's `dma_to` / `dma_from` on a stream: `h.tx.dma_to()` on the
`Fifo<T>` of an `in` stream and `h.rx.dma_from()` on an `out` stream give
a `hal.traits.DmaTarget` (docs/dma.md §2) — the machine's FIFO register
(`TXF M` at block B's base + 0x10 + 4M, `RXF M` at + 0x20 + 4M, from the
manifest's `PIO0_BASE`, `PIO1_BASE`) and its DREQ (`DREQ_PIOB + M`, RX
`+ 4 + M`) — which `hal.dma` takes as a transfer's other end:

```
let strip = ws2812.load(data = GPIO16).start()
let t = dma.channel(DMA0).start(dma.buffer32(&mut FRAME), strip.tx.dma_to())
let (frame, ch) = await t.done()
```

The checker types them (`program_method`, src/check.c: the struct
`DmaTarget` of the loaded `hal.traits`, which the PIO engine's `hal.gyr`
uses, so it is there with the engine); the lowering calls the engine's
`dma_to` / `dma_from` `<B, M, O>(img, k)` like any method (no `_uN`
suffix). The DMA writes the buffer's words as they are, so a stream that
shifts left wants them shifted already (what `push` does with `adj[k]`).
The cpu engine has no `dma_to`: a program on it is refused at the call.
`test/dma/ws2812.gyr` feeds the WS2812 program sixteen words by DMA: the
same GPIO16 timeline as `ws2812_spin.gyr`, no gap (docs/dma.md §9). This
is what the ws2812 driver (task 42) uses.

### 14.5 PIO2, the RP2350's third block

The RP2350 has three PIO blocks (docs/sim_pio.md), the RP2040 two. The
runtime is one file for both parts, and the RP2040 has no PIO2 registers
to name, so blocks 0 and 1 are written by their registers' names (regs.gyr)
and block 2 through hooks of the RP2350's manifest, `pio2_reset`,
`pio2_enabled` / `pio2_ctrl` (CTRL), `pio2_fstat`, `pio2_flags`,
`pio2_clear`, `pio2_force` (IRQ, IRQ_FORCE), `pio2_imem(a, w)`,
`pio2_sm<M>(r, v)` (CLKDIV, EXECCTRL, SHIFTCTRL, PINCTRL, INSTR),
`pio2_txf<M>`, `pio2_rxf<M>`, `pio2_inte_on(src)` (one store to
IRQ0_INTE's set alias), `pio2_nvic`, `pio2_ints`, `pio2_inte`,
`pio2_set_inte` (the handler's, `#[isr_safe]`), and the constants
`PIO_BLOCKS` (3), `PIO2_BASE` and `DREQ_PIO2` (16, for `dma_to` /
`dma_from`). The RP2040's manifest has the same names, empty, and
`PIO_BLOCKS` 2: assign.gyr places programs on that many blocks, so nothing
calls them there. A pin goes to block 2 with function 8 (6 + B). The
waits' handler is `hal.engines.pio.irq2` (`#[isr(PIO2_IRQ_0)]`, bound by
`wanted2()`), whose vector the RP2040 does not have: the manifest pass
lets a library's handler of a missing vector through, and only binding
it would be an error (docs/manifest.md §6). Each block-2 branch is a
value-generic `if B == 2`, so a program on blocks 0 and 1 is the size it
was.

Tests: `test/program/pio/err_blocks3.gyr` (three 20-word programs fill
the RP2350's three blocks, a fourth is refused naming all three),
`test/program/pio/block2/` (`[program.nibbles] block = 2`): `nibbles2.gyr`
(words awaited: the full FIFO waits on PIO2_IRQ_0, taken once) and
`dma2.gyr` (words by DMA, DREQ 16), whose bus values compare.sh checks
against block 0's run: within 0 ns.

## 15. Programs on the simulator

`test/sim/pio/timing.sh` runs the Gyr programs of `test/program/pio/`
that load lowered programs on the RP2040 simulator (docs/sim_pio.md),
with scripts of its own, and checks what each does relative to its own
edges (when main gets to `load` depends on the code before it, which a
golden would pin): `ws2812_load.gyr` (the concept's body on GPIO16, two
words; its VCD as the hand-lowered case's: 368..376 / 872..880 ns highs,
periods 1248..1256 ns, the line low between the words), `steps.gyr` (the
cost model edge by edge, side-set and delay loops: every edge of 63
passes at its offset, 328, 1136 and 1144 ns into a 1176-ns pass),
`branch.gyr` (an if's two paths: highs of 16 ns in 152-ns passes, then
48 in 128), `uart_echo.gyr` (uart_rx, an input program fed by a script's
UART on GPIO1, popped by main and pushed to uart_tx, whose GPIO0 the
script's decoder reads back: `"Gyr\n"` at 115200 baud), `sampler.gyr`
(an input program on scripted pin changes, its WAIT GPIO words given the
pin load got: 0xa5 and 0x3c) and `handle.gyr` (every method of the
handle, a stream taken out of it as a value, set_clock's arithmetic: no
trap, the machine runs).

## 16. Tests

- `test/program/`: `gyr check --programs` dumps of seven bodies — the
  concept's WS2812 verbatim (`ws2812.gyr`, 10 cycles), a UART transmitter
  with a counted loop (`uart_tx.gyr`, 80 cycles = 10 bits of 8), SPI shift
  out/in (`spi.gyr`), a balanced quadrature decoder with if/else and pin
  waits (`quadrature.gyr`), counted loops, irq and durations (`pacer.gyr`),
  expressions, an else-if chain and an asm body (`shifts.gyr`); the body
  errors (`err_*.gyr`: unknown statement and name, wait units and clock,
  unbalanced branches, directions, limits), each at the body's own line
  and column; the header errors (`err_header_*.gyr`); quantities out of
  the unit table's range (`err_qty_*.gyr`); a library without std.program
  (`nostd/no_library.gyr`); the library as a module (`use_library.gyr`).
- `test/types/ok_program_*.gyr`, `err_program_*.gyr`: the handle.
- `test/parse/ast.gyr` (the header nodes), `test/parse/errors_program.gyr`
  (brackets, depth, header lines), `test/format/program.gyr` (verbatim).
- `test/comptime/comptime_fn.gyr`, `err_comptime_attr.gyr`,
  `test/ir/err_comptime_call.gyr`: `#[comptime]`.
- `test/lsp/program.lsp`: a body's diagnostic in the editor.
- The PIO engine: `test/program/{ws2812,uart_tx,spi,quadrature,pacer}.gyr`
  with `--target rp2040` print each body's lowered form under its AST;
  `test/program/pio/`: `asm.gyr` (pico-sdk's ws2812.pio, every pioasm
  form, shifts.gyr's asm body), `lower.gyr` (side-set, delay loops,
  variables and ifs, presets, a body that runs once, WAIT GPIO), the runs
  of §15, `ws2812_load.gyr` (`gyr size`: the flash constant and the
  slots), `ws2812_async.gyr` and `ws2812_spin.gyr` (§14.2), and the refusals — `err_33.gyr` (33 words), `pinned/` (two
  20-word programs on one block), `err_blocks.gyr` (both blocks full),
  `machines/` (a fifth machine), `err_claim.gyr`, `err_twice.gyr`,
`err_clock.gyr`, `err_groups.gyr`, `err_body.gyr`,
  `err_asm.gyr`, `toml/`; `handle.gyr` (every method; test/thumb_corpus.sh
  builds and runs it). `test_sim_pio` checks the dumps' pioasm against
  `pio_disasm`; `test/sim/pio/timing.sh` the WS2812 run's VCD. Against
  the cpu engine in `test/program/cpu/compare.sh` (§17.9), on the
  RP2350's and the RP2040's PIO: `irq_cpu.gyr` (flags raised and cleared
  from the CPU, §4), `clock.gyr` (set_clock), `nibbles.gyr` (a computed
  value to four pins), and on the RP2350 `block2/` (PIO2, §14.5);
  `sample4.gyr` and `.run.sim` (four pins read on the RP2350, whose pads
  the load un-isolates, §14.1); `err_pins.gyr` (a group past the part's
  pins), `err_blocks3.gyr` (three blocks full on the RP2350).

## 17. The cpu engine (`std/hal/engines/cpu/`)

doc.pdf's engine table: "CPU — every part, every host — everything, as a
timer-ISR bit-bang; the compiler checks the cycle contract against F_CPU
and refuses when the CPU is too slow — fallback, Tier 0 parts,
simulation"; the plan (task 40): "the same sequence AST lowered to a
timer-ISR bit-bang with the cycle contract checked by gyr timing against
F_CPU, and refused when the CPU is too slow for the body's shortest
wait". The honest engineering problem is WS2812's 375 ns: 6 cycles of a
16 MHz AVR, less than an interrupt's entry. So the engine lowers a body to
**cycle-counted machine code of the core itself**, and runs it one of two
ways: as a **burst**, with interrupts masked from one wait for the CPU to
the next (§17.3–§17.4), or, when every gap between its pin events is long
enough, in **isr mode**: one step between two waits a call of a hardware
timer's compare interrupt, the core free in between (§17.11). The
engine chooses by a rule, which gyr.toml can override.

Files: `cpu.gyr` (Image, `lower`, `contract`), `gen.gyr` (the walk, the
timing, streams, pins, loops, ifs), `isr.gyr` (isr mode: the selection,
the step table, yields), `tick0/`, `tick1/` (the timer's interrupt of each
state slot, family files), `isa.avr.gyr` / `isa.arm.gyr` (the
instruction set's half: encodings, cycles, registers, the routine's
entry, exit, pulls and pushes; one family file each, docs/manifest.md
§19), `assign.gyr`, `dump.gyr`, `hal.avr.gyr` / `hal.arm.gyr` (the runtime).

### 17.1 Which programs run on it

Every part has it: a device whose CAPS.programs is `""` (the ATtiny85,
the ATmega328P: the plan's ATtiny1614, which the tree does not have)
runs every loaded program on it without being asked; a part with an
engine of its own runs one on it when gyr.toml says `[program.NAME]
engine = "cpu"` (the RP2040: `test/program/cpu/rp2040/`, the RP2350:
`test/program/cpu/rp2350/`). `exact-timing` (docs/manifest.md
§17) is what makes it exact: the AVRs run from flash with fixed cycles;
an RP2 part, whose XIP flash is not exact, runs the routine from SRAM —
`load` copies it there (§17.6), as `#[ram]` places functions there
(docs/thumb.md §15, which says why the engine keeps its own copy). A driver that requires `programs |
exact-timing` (task 42) builds on every part of the tree and gets PIO or
this engine from the compiler.

### 17.2 The Image, the places, gyr size

```
pub struct Image {
    code: [u16; MAX_CODE], len: u16,   // the routine: AVR words / Thumb halfwords, position independent
    drive: u8, counts: [u8; 8],        // the driven groups, pins per group
    ins: u8, outs: u8, adj: [u8; 4],   // the stream of each direction, push's shift (PIO's §12.3)
    cycles: u32, hz: u32, clock: u32,  // the body's cycles, the core clock and the program clock
    regs: u8, start: u16, stack: u8,   // registers kept, the first resume point, bytes pushed
}
```

MAX_CODE is 256 halfwords on both families (the flash constant `P.image`
holds them all: 552 bytes on AVR); a longer routine is refused naming
MAX_CODE. Pins are load's (§14), so one Image serves any pins. `assign`
gives each loaded program a **state slot** (`machine`; block and offset
0): STATES = 2 on both families, the third program refused naming the
two (`… needs a state slot of the cpu engine, which runs 2 programs on
this part: 'a', 'b'`). gyr size prints a program whose Image has a
`code` field (found by name) as `  bytes  program` / `    214  ws2812:
cpu slot 0`: the routine's bytes.

### 17.3 The lowering and the cycle contract

One walk over the AST in order (`gen.gyr`), emitting code and keeping two
clocks on the path being emitted: `c`, core cycles since the region
began, and `te`, program cycles since then. The core clock is
`DEVICE.clock` (F_CPU: gyr.toml's `[target] clock`), a program cycle
`hz / clock` core cycles (one, without a clock line); `want(te) =
round(te × hz / clock)`.

- A **region** begins where the routine resumes (its start, after a
  stall), after a word is taken from or given to a FIFO (outside the
  count, as a stalled stream is on PIO: "idle low between words" for
  WS2812) and after a wait on a pin. The region's first constraint point
  fixes its lag, as early as the code allows; after a wait on a pin no
  earlier than its program cycles after the wait (the lag's *floor*, 0),
  as PIO times the instructions after a `WAIT` (a receiver's `wait 10`
  before its first sample is kept).
- A **pin event** (a write's store, a read's load) is a constraint point:
  its instruction comes at `want(te) + lag`, the region's lag, which the
  region's first constraint point fixes; the code before it is padded to
  that cycle (`nop`, `rjmp .+0` / `b .+2`, and for 8 or more a counted
  loop, 3 cycles a pass). An if's join is one too, on both paths, and an
  if's test when nothing before fixed the lag.
- **Too slow**: code that reaches a constraint point after its cycle is
  refused there, at the wait before it when there is one: `too slow for
  the cpu engine at 8000000 Hz: wait 2 cannot be met: the pin write after
  it comes 3 program cycles (3 cycles) after the pin write before it, and
  the cpu engine's code between them takes 5 cycles`
  (`test/program/cpu/t85/err_slow.gyr`, the WS2812 body on an 8 MHz
  ATtiny85: `data = 1`'s store, 2 cycles, and `data = b`'s toggle from
  the bit, 3, where the body gives 3). The engine's minimum is what its
  code takes, so this is the error; a hand-tuned routine could skip a
  store on one path and meet it.
- A **loop's head** needs no cycle of its own: the jump back is padded so
  that a pass takes exactly its program cycles, so the head is reached
  as early against its ideal cycle on every pass as on the way in, and
  the pads inside the pass put every pass's events on their cycles. The
  way in is padded so that the head comes no earlier than the pass's first
  event needs: the pass is walked once without keeping what it emits (a
  probe) to find that event's earliest cycle. A pass that is too long is
  refused at its last statement (`the loop's next pass`).
- After a counted loop the walk goes on `n − 1` passes later, in cycles
  and program cycles.

**Tolerance.** With an integer ratio (16 MHz for an 8 MHz program) every
event is on its cycle. Otherwise each is within half a core cycle of its
ideal time measured from the start of its region or loop pass, and a
pass's length within half a cycle of its ideal: the contract's
tolerance is **one core cycle** (62.5 ns at 16 MHz, 8 ns at 125 MHz),
well inside WS2812's ±150 ns.

**The contract** (`contract(h, b, toks) -> Contract`, an optional engine
function the compiler calls after `lower`, §10.1): the routine and, for
every pin event and every loop pass, its **anchor** (the region's start,
a loop's head, or a counted loop's exit), the halfword ranges run from
there, and the core cycles they must take. `src/contract.c` counts each
path again with the instruction set's own cycle table (`stack_code_path`
in `src/stack.c`: `avr_decode`/`avr_cycles`, `cm_decode`/`cm_cycles`; a
range's last instruction a branch taken when the next range starts
elsewhere; the engine's delay loops 3 cycles a pass; on Thumb a load or
store through r1, the SIO, at the SIO block's cost) and refuses a
difference at the statement: `the cpu engine's routine reaches a pin
write here N core cycles after its anchor by the instruction set's cycle
table, where its contract says M`. `gyr timing` prints, after its
table, each loaded program's contract with both numbers
(`test/program/cpu/m328p/timing.gyr`):

```
program ws2812 on the cpu engine at 16000000 Hz: its cycle contract, counted with the instruction set's cycles
     want  counted  at       what
        2        2  @11:9    a pin write, 1 program cycle from its anchor
        8        8  @13:9    a pin write, 4 program cycles from its anchor
       16       16  @15:9    a pin write, 8 program cycles from its anchor
       20       20  @9:5     a pass of the loop, 10 program cycles from its anchor
```

**Streams.** A stream is a shift register (AVR: the bytes its bit count
needs; Thumb: one register) with static positions. `next(n)` is the
register's bits at the pass's offset, used where they are (a 1-bit value
is a bit test); the register is shifted after the last statement of a
loop pass that reads them, and a variable still bound to them is copied
out first when it lives on. A forever loop whose pass takes k bits of a
stream takes a whole share of a word (`count % k == 0`, from a word's
start): its head takes the next word when the pass counter runs out
(`dec ; breq` to an out-of-line pull), or every pass when a pass takes a
word. A counted loop keeps to one word. An out stream is built the same
way and given to the FIFO when its word is full (at a pass's end, or
after the statement or loop that fills it). Refused, at the statement:
two in or two out streams, paths through a loop taking different bits,
a share that does not divide the word, a counted loop crossing a word.
The cpu engine takes a word at the top of the pass that uses its first
bits, so with an empty FIFO it stalls before the pass's first statement
where PIO stalls at the next() (the WS2812 body: the same place).

**Pins.** A group is driven by toggling: AVR writes its bits to PINx,
Thumb to GPIO_OUT_XOR, so nothing else of the port is touched. The walk
knows what a group holds — a constant, a 1-bit value (a stream's bit or a
variable's), or what its register `cur` holds — and computes the toggle
from that: a constant to a constant is one store of a mask; a constant
to a bit a skip and a store (AVR: `mov t, mask ; sbrc b ; clr t ; st X,
t`); anything else through `cur`. A loop whose pass leaves a group other
than it found it keeps that group in `cur` from its head on; joins that
disagree read the group's output latch again. A constant goes to a group
of any size (`x << first pin` computed at the entry from the mask). A
computed value goes to a group of any size, as PIO's `OUT PINS, n` /
`MOV PINS` take it: its low `count` bits, the group's first pin its bit 0,
in one store, so the pins change together. On AVR the bits are put in
place one by one from the mask's lowest bit (a register the entry
computes, `L = mask & −mask`, walked up with `add`: `sbrc v, i ; or t, L`,
3 cycles a pin either way), the toggle `t ^ cur` stored to PINx and cur
updated (`isa_pin_write_wide`); on Thumb the value is masked to `count`
bits and shifted up by the group's first pin, which the state holds
(`ldrb` of `S_PTR + g`, `lsls` by the register), the toggle stored to
GPIO_OUT_XOR. A read of a 1-pin group is 0 or 1; a read of a larger group
is a number, its first pin bit 0 (`IN PINS, n`'s order): on AVR each pin
from the top tested against a bit walked down from the mask's top one and
its carry rotated in (5 cycles a pin) into the group's own read register;
on Thumb GPIO_IN masked and shifted down by the first pin. A stream's
`next(n)` is a number of n bits whose first bit taken is its top bit when
the stream shifts left (what PIO's `OUT` of a left-shifting OSR gives:
the word's top bits) and its bit 0 when it shifts right; the AVR half had
the left case reversed for n > 1 until the wide writes needed it, which no
earlier body showed. `test/program/pio/nibbles.gyr` (two words' nibbles,
top first, 5 us each, on four pins) runs against `m328p/nibbles_run.gyr`
and `PART/nibbles/` in compare.sh (§17.9); `sample4` reads four pins at a
clock's edges and pushes them (`m328p/sample4_run.sim`, `PART/sample4/`,
`pio/sample4.run.sim`: 0xa5 and 0x3c on all of them).

**Values.** Variables of up to 32 bits in registers; an expression is
computed from the left, one operation at a time (`x + (y & 3)` wants its
right side in a variable), shifts by a constant. As a burst, `wait irq N`
stalls the routine (`ST_IRQ`, as `irq wait N` does) until the state's
flags change, which the CPU's `irq_set(n)` does (§4): a burst masks
interrupts, so no other program raises a flag while it runs; in isr mode
it is polled from the timer (§17.11.3). A forever loop that never waits
for the CPU (no stream op, no `irq wait`, no `wait irq`) is refused as a
burst: it would hold the core for ever with interrupts masked; in isr
mode it is a body like any other. `asm { }` is refused in both modes:
it is pioasm, PIO's instruction set, which means nothing to a core, and
the error says where it runs (`program 'raw': asm { } is pioasm, which
only the PIO engine runs: give the program to it with [program.raw]
engine = "pio" on a part whose CAPS.programs is "pio" (the RP2040, the
RP2350); the cpu engine has no raw form`, `m328p/err_asm.gyr`).

### 17.4 At run time

The runtime calls the routine through `run_code(state, routine) ->
status` (docs/ir.md §4) with the program's slot of `STATE` (in isr mode the
slot of the state it shares with the timer's interrupt, §17.11.5). The
table is the burst's:

| method | what it does |
|---|---|
| `load(pins, more)` | the slot set up (each group's PINx and mask, or first pin and mask), the routine run once: its start drives each driven group's pins low and makes them outputs, then stops before the body (`ST_FRESH`) |
| `start()` | running; the routine run until it stalls (an input body: until its first word) |
| `stop()` | not run again until `start` (a burst has always ended: it masks interrupts) |
| `restart()` | the routine's start again (driven pins low, counters reset, the FIFOs kept), then on |
| `set_clock(f)` | refused at the call (`check_call`, §17.11.7): a burst's timing is cycle-counted code fixed for the core's clock when the body is lowered |
| `push(v)` / `try_push(v)` | `v << adj` into the 4-word FIFO (await / false while full), then the routine run: a burst that sends what it has |
| `pop()` / `try_pop()` | the routine run, then the oldest word (await / None while empty); not run again after, so the core has the word at once |
| `irq(n)` | until the body has raised flag n, which is then cleared and the routine run (a body at `irq wait n` goes on) |
| `irq_set(n)`, `irq_clear(n)` | flag n of the state raised / cleared, then the routine run (a body at `wait irq n` / `irq wait n` goes on) |

`.block()` forms spin. The routine runs while it can go on (`kick`):
fresh, an in FIFO no longer empty, an out FIFO no longer full, a flag the
CPU cleared. A wait on a pin spins inside the routine, unless the out
FIFO holds words for the CPU: then it returns (`ST_PIN`) and is looked at
again each time the CPU calls in — so an input body hands each word over
between bursts, and an edge that comes while the CPU takes one is that
much late (`compare.sh`'s sampler leaves 200 us between its bytes). The
stalls: `ST_IN` (FIFO empty), `ST_OUT` (full), `ST_IRQ`, `ST_PIN`,
`ST_DONE` (a body that ends). The pin bytes: an AVR pin's is its port's
PINx I/O address × 8 + its bit (`program_pins` in `src/ir_lower.c`, from
the manifest's `PINx` registers), so the runtime names no port.

### 17.5 AVR

`isa.avr.gyr`: the classic cores' cycles (ld, st, ldd, std 2; rjmp, ijmp
2; icall 3; ret 4; a branch 1, 2 taken; a skip over one word 2 with the
skipped one-cycle instruction). Registers: r1 zero, Y the state, X group
0's PINx, Z group 1's (another group's for its access), r24/r25 the pin
writes' temporaries, r18–r21 an expression's, r23 the delay loops', r2–r17
and r22 allocated (`take_reg`; out of them: an error) and kept in the
state between calls. The entry (at the end, reached by the first word's
`rjmp`): r2–r17 used and Y pushed, `SREG` kept, `cli`, X, the masks and
the kept registers loaded, then `ijmp` to the resume point (the routine's
word address, which icall left in Z, plus the state's `res`). A stall
stores `res` and the status and leaves by the exit, which stores the kept
registers, restores `SREG` and pops. The state (`hal.avr.gyr`'s `State`,
84 bytes): the rings first so nothing is padded, the hot bytes within
`ldd`'s 63. The intrinsic is docs/avr.md §6.10; `gyr stack` counts its
22 bytes (docs/stack.md §3).

### 17.6 Thumb

`isa.arm.gyr`: ARMv6-M Thumb on both cores, the Cortex-M0+ (`ArmV6m`, the
RP2040) and the Cortex-M33 (`ArmV8mMain`, the RP2350), with the cycles
from zero-wait memory, which are the same for these 16-bit instructions
on both (docs/sim_cm.md §3, §3.2); loads and stores at their region's
cost — the SIO's (BLOCKS, 1 on both parts) through r1, SRAM's 2 through
r0. `isa_kind` takes the core from the manifest's `DEVICE.arch` (1 the
M0+, 2 the M33; another core is refused until it has its costs) and puts
it in the contract, whose check decodes and times the routine as that
core's (§17.3, docs/stack.md §11). The SIO's GPIO registers are found by
its block's `layout` parameter: `GPIO_OUT_CLR`, `GPIO_OUT_XOR` and
`GPIO_OE_SET` at 0x18, 0x1c and 0x24 on the RP2040, at 0x20, 0x28 and
0x38 with `layout 2` (the RP2350). Registers: r0
the state, r1 the SIO's base, r2/r3 temporaries, r12 the routine's
address at the entry, r4–r7 and r8–r11 allocated (a high one moved
through r2 or r3), all pushed at the entry (36 bytes), PRIMASK kept and
set. `load` copies the Image's code into the slot's `CODE` buffer in SRAM
(1 KB for both slots), gives the groups' pins to the SIO (hal.gpio's
`sio(pin)`: the function, and on a part whose pads start isolated, the
RP2350's `PAD_ISO`, the pad too), and the routine runs there: exact cycles, no XIP
miss. The intrinsic is docs/thumb.md §6.12.

### 17.7 The dump

Under std.program's lines, with the body (the engine's 5-argument `dump(h,
b, img, at, out)`, which lowers it again):

```
  cpu: 232 bytes of code at 16000000 Hz (2 core cycles a program cycle), a burst; keeps 5 registers, pushes 8 bytes
  contract   program  core  from its anchor (region start, loop head or exit)
  @7:9           1     2  write
  ...
  placed     cpu slot 0
```

### 17.8 Sizes

The WS2812 body: a 232-byte routine on the ATmega328P (the Image 552
bytes of flash, the state 84 bytes of RAM a slot); `ws2812_run.gyr` builds
to 1280 bytes of flash and 168 of RAM. On the RP2040 a 214-byte routine,
the Image 552 bytes, `CODE` 1 KB and `STATE` 232 bytes of RAM.

### 17.9 Tests

`test/program/cpu/`: `m328p/` (`gyr.toml`: the ATmega328P at 16 MHz):
`ws2812.gyr` (the dump: no engine asked for, the cpu engine's), `uart_tx.gyr`
and `spi.gyr` (1 MHz) and `sampler.gyr` (an input body) dumps,
`ws2812_run.gyr` and `sampler_run.gyr` (gyr size), `timing.gyr` (gyr
timing's contract), `irq_run.gyr` (a body that waits for the CPU's flags),
`wide.gyr` (a computed value to four pins), `nibbles_run.gyr` and
`sample4_run.gyr` / `.sim` (four pins written, four read), the refusals
`err_spi.gyr` (too slow at 4 MHz), `err_asm.gyr`, `err_clock.gyr`
(set_clock on a burst), `err_port.gyr` (a group out of its port); `t85/`
(the ATtiny85 at 8
MHz): `err_slow.gyr` (the too-slow error naming the wait), `err_forever.gyr`;
`rp2040/` and `rp2350/` (`engine = "cpu"`): `ws2812.gyr`, `ws2812_run.gyr`, and
on the RP2350 `timing.gyr` (the contract counted with the M33's decoder
and cycles, at 150 MHz) and `stack.gyr` (the `blx` counted); `pio_avr/`:
`err_pio.gyr`. `test/ir/run_code.gyr` shows the intrinsic.

**`compare.sh GYR ROOT [PART]`** (test/run.sh's `program:cpu` for the
RP2040 and `program:cpu_rp2350`) runs `m328p/ws2812_run.gyr` on the
ATmega328P simulator, `test/program/pio/ws2812_load.gyr` on PART's, and
`PART/ws2812_run.gyr` (the cpu engine on PART itself: 125 MHz on the
RP2040, 150 on the RP2350), and compares each cpu run's VCD with PART's
PIO run: both words decode to 0xa5c30f and 0x5a3c96, every high and every
bit period within the contract's tolerance (62.5 ns) of the PIO's —
measured: within 5 and 6 ns on the ATmega328P, 8 ns on the RP2040; against
the RP2350's PIO within 5 and 3.3 ns on the ATmega328P and 6.7 ns for the
cpu engine on the RP2350 — and the line low between the words (105.6 and
83.1 us; 82.9 on the RP2350). (A VCD at 150 MHz is in femtoseconds.)
Then four pins: `test/program/pio/nibbles.gyr` on PART's PIO against
`m328p/nibbles_run.gyr` and `PART/nibbles/nibbles_run.gyr`: the values
1..15, 0 in order, each within 0 ns of the PIO's offset from its word's
first (tolerances 62.5 and 8 ns; between the words a burst stalls where
PIO has the second word queued). Then the flags from the CPU:
`test/program/pio/irq_cpu.gyr` on PART's PIO
against `m328p/irq_run.gyr` and `PART/irq/irq_run.gyr` (bursts): a body
that waits for flag 0 (`irq_set`), pulses 5 us, waits at `irq wait 1`
until `irq_clear`, pulses 10 us, three times — six highs each, every one
within 0 ns of the PIO's (tolerances 62.5 and 8 ns). Then set_clock:
`test/program/pio/clock.gyr` (a 9600-baud transmitter whose clock main
halves before its first word: CLKDIV) against `isr/clock_run.gyr` and
`PART/clock/clock_run.gyr` (the cpu engine in isr mode, its step table
rescaled, §17.11.7): `"Hi!\n"` at 4800 baud from all three, every edge of
each frame within 4.4 us of the PIO's offset from the start bit on the
ATmega328P (tolerance 10 us), 0.7 us on the RP2040 and 1.3 us on the
RP2350 (3.5 us). Then `sampler_run.gyr` with two
bytes clocked in by a script: popped by main, which shows them on PB2 and
PB3.

### 17.10 What the engine refuses, and what is not done

Closed since task 40: computed values to and reads of groups of several
pins (§17.3), `wait irq N` as a burst and the CPU's `irq_set` /
`irq_clear` (§4, §17.3), `set_clock` in isr mode (§17.11.7), isr mode on
the ATtiny85 (§17.11.5). Refused by design, each an error at the user's
token:

- **Two in or two out streams** (`program 'two' has two in streams, 'a'
  and 'b': the cpu engine keeps one FIFO from the CPU, as a PIO state
  machine has one, so that a body runs on either engine`,
  `m328p/err_streams.gyr`): a PIO state machine has one TX and one RX
  FIFO, and PIO refuses the same body (`pio/err_groups.gyr`). The concept's
  rule is that the compiler picks the engine from the manifest; a body
  only the cpu engine took would build on an AVR and fail on an RP2 part,
  so the cpu engine keeps to what every engine can run.
- **`asm { }`** (§17.3: pioasm, PIO's instruction set; the error names
  `[program.NAME] engine = "pio"`).
- **`set_clock` on a burst** (§17.11.7: cycle-counted code at the core's
  clock).

Not done:

- **The isr mode's step cost on AVR.** A step from Timer1's compare is
  495 to 930 cycles on the ATmega328P (`gyr sim --profile` of
  `isr/uart_tx.gyr`: `tick0.fired` inclusive; of it `due` 250, `plan`
  132 within it, `set_compare` 25, the routine 97 to 130, the rest the
  handler's entry and exit, `slide` and the wakes), so the round trip
  `isa_yield_min()` is 700 cycles and the minimum gap 924: a 9600-baud
  transmitter runs in isr mode with the core asleep 40 % of a bit, a
  9600-baud receiver only as a burst (its first sample comes less than
  two polls after the start edge), and a receiver and a transmitter
  together in isr mode only at 2400 baud (`isr/echo.gyr`). Cutting it to
  the some 150 cycles that would run both at 9600 means moving the
  scheduling out of the Gyr runtime into the routine itself — the
  routine writing the next compare from a 16-bit step table, one
  `ldd`/`add`/`sts` sequence per step, with no 24-bit `now24` and no
  chunking in the common case — and a start-bit wait on a pin-change
  interrupt instead of polling; then measuring `isa_yield_min()` and
  the minimum again on all three parts and re-locking every isr golden
  and `isr.sh`'s numbers. That is a rewrite of the AVR isr runtime and of
  the routine's exit, and is not done here: the rule and its constants
  are as task 40 measured them.

### 17.11 Isr mode

The plan's form of the engine: "the same sequence AST lowered to a
timer-ISR bit-bang with the cycle contract checked by gyr timing against
F_CPU". The walk is the burst's (§17.3), cycle for cycle, with every pad
long enough to give the core back turned into a **yield**: the routine
stores the index of a step table entry in its state, stalls with
`ST_TIME`, and resumes where the pad would have ended when the timer's
compare comes. Between two steps the core runs tasks or sleeps.

#### 17.11.1 Which mode

The selection (`isr.gyr`, `choose_mode`) reads a first walk of the body as
a burst (the *scan*: no too-slow errors, no code kept, `wait irq` and a
forever loop that never stalls let through). It records, in program
cycles, every gap between two pin events of one region (a write's store, a
read's load; two in one statement are one), across each loop's back edge
too, and for a region that begins at a wait on a pin the time from the
wait to its first event. In core cycles at F_CPU:

- **isr mode** when every gap is at least the family's **minimum**,
  `isa_isr_min()` = the round trip of a yield (`isa_yield_min()`: from a
  step's stall through the runtime, the return from the interrupt, the
  next interrupt's entry and the routine's entry to the next step's first
  instruction, measured on the simulator and rounded up: 700 cycles on
  AVR, 1200 on the Cortex-M parts) + a step's own code (64, 100) + an
  allowance for other interrupts that may delay a step (160, 300): **924**
  on AVR, **1600** on the RP2 parts; and every wait on a pin can be polled
  (§17.11.3): its first event comes at least two poll periods after it;
  and no gap is longer than the timer counts in this mode (2^22 ticks);
- a **burst** otherwise, and on a part whose manifest names no timer for
  the engine (`CPU_TIMER_HZ` 0);
- `[program.NAME] mode = "burst"` or `"isr"` in gyr.toml forces one
  (`ct_toml_programs`, comptime_io.c; on a program another engine runs it
  is `[program.p] mode is the cpu engine's; program 'p' runs on engine
  'pio'`). Isr where the rule fails is an error at gyr.toml naming why:
  `program 'ws2812' cannot run in isr mode on the cpu engine: two of its
  pin events are 6 cycles apart (3 program cycles) at line 14, where a
  step from the timer's interrupt needs at least 924`
  (`isr/err_forced/`); the other reasons name the wait on a pin that
  cannot be polled, or the gap too long for the timer.

The 9600-baud transmitter (8 program cycles a bit at 76.8 kHz) has gaps
of 1666 cycles at 16 MHz and 13 020 at 125 MHz: isr mode on all three
parts; WS2812 (6 cycles) is a burst. The mode reaches the compiler in
`Header.mode` and `mode_sp` (std.program, set by program.c from
gyr.toml).

`gyr check --programs` prints the choice under the engine's first line
(`isr/uart_tx.gyr`, `m328p/ws2812.gyr`):

```
  cpu: 358 bytes of code at 16000000 Hz (208.333 core cycles a program cycle), isr mode; keeps 4 registers, pushes 7 bytes
  mode       isr: shortest gap 1666 cycles (@15:13) >= minimum 924; 6 steps in its table
  mode       burst: shortest gap 6 cycles (@14:9) < isr minimum 924
```

(`; a pin waited for polled every N cycles` when there is one, `(gyr.toml)`
when forced). `gyr timing` prints it after the contract, and the jitter
(§17.11.4).

#### 17.11.2 Steps and the timeline

All times of a program in isr mode are in ticks of the timer, with a
fraction (the runtime keeps 1/256 ticks, modulo 2^32): Timer1's ticks are
core cycles on the ATmega328P (normal mode at clk/1), TIMER's are
microseconds on the RP2 parts. Each region has an **anchor**: the time of
its cycle 0, which the routine reads from the timer's count where the
region begins (the slot `RAW`, with `REGF` naming the entry of the cycles
from the read to cycle 0). A yield's entry is the time, from the anchor,
of the point where the pad would have ended (its exact cycle, `te ×
F_CPU / clock` with the region's lag, less the resume point's own code):
the runtime schedules the compare at **anchor + entry**, absolutely, so
no error adds up from step to step; the fraction carries the 104.17 µs of
a 9600-baud bit at 1 µs ticks (each edge within a tick of its time, the
frame's length exact). After the yield the walk goes on at the pad's end:
the next pin event is in a step that began at its compare, the event at a
fixed number of cycles after the step's first instruction.

- A region's first step is its **lead**: in isr mode a region begins with
  a yield of `isa_yield_min()` cycles, so that every pin event of the
  region is in a step an interrupt began, all late by the same latency. A
  lead that starts late (another interrupt held it up: the runtime keeps,
  per program, the least lateness of a step, the interrupt's own latency,
  and compares) moves the region's anchor on by its extra lateness, so the
  region's events keep their gaps; after a wait on a pin it does not (the
  edge is the region's time).
- A statement whose event needs a pad of `isa_yield_min()` or more gets
  its yield before its own code (`decide`: the statement walked once
  without keeping what it emits, to find its event's cycle), so nothing it
  computes in temporaries is lost; a group whose value is a temporary's is
  moved to its own register first. A join's pad (an if's end) and a
  loop's back edge may yield where they are.
- A loop whose pass yields, in the region of its head, **moves**: its
  back edge stores `ADV`, the entry of the pass's exact length, and the
  runtime moves the anchor on by it at the next yield, so the walk's one
  pass times every pass (a counted loop clears `ADV` on its last pass and
  is not extrapolated). Every way through such a pass must yield, or none
  (`… every way through this loop's pass must wait for the timer, or
  none`). A loop that takes a word at its head (a region a pass) does not
  move.
- A word loop's out-of-line pull or push (§17.3) stalls out of line; on
  that way it sets `REGF` to restart the anchor from the compare it
  resumes at.

The table is in the Image's code array, after the routine: `code[MAX_CODE
- 1]` is `0x8000 | entries` (assign.gyr reads the mark), entry k (from 1)
the two halfwords at `MAX_CODE - 1 - 2k`, low first, a signed number of
1/256 ticks; at most `MAX_DT` = 16 entries (`… needs more than 16
different steps on the cpu engine's timer (MAX_DT)`), and routine and
table together within MAX_CODE. A slot's value is an entry's index, with
bit 7 set for one that counts from the step's own compare (a poll; `REGF`
after a stall) and bit 6 for a lead. The slots: AVR `S_SLOT` 59..61
(`NEXT`, `ADV`, `REGF`) and `S_RAW` 62..63, the kept registers from
`S_IREGS` 64 (19 bytes at most in this mode); Thumb `NEXT` in the state's
spare byte 17, `RAW`, `REGF`, `ADV` the last three words of the kept
registers' space (5 registers in this mode). A burst's routine and state
are as before: its programs do not grow.

#### 17.11.3 Waits

- **A wait on a pin** is polled: its check resumes from the timer every
  poll period `P` (an entry from the step's own compare) until the pin
  holds, then the region begins. `P` is a quarter of the shortest time
  from a wait on a pin to the first event after it, at least two round
  trips (a poll step takes about one): 1400 cycles on AVR. The edge is
  seen up to `P` late; the region's lag floor is `−P/2` (§17.3), so its
  events come, on average, at their time after the edge: the tolerance of
  a region after a wait on a pin is `±P/2` more. A poll that comes late
  looks again `SOON` from then instead of at once. A body whose first
  event after a wait on a pin comes less than `2P` after it is a burst
  (the 9600-baud receiver at 16 MHz, `isr/rx9600.gyr`; at 4800 baud,
  `isr/rx.gyr`, and on the RP2 parts at 9600 it is in isr mode).
- **`wait irq N`** is polled the same way (at least two round trips): it
  holds when flag N is set, which it clears. The programs in isr mode
  share one flags byte, which the runtime gives each routine before its
  step and takes back after, so another program's `irq N` (or `irq set
  N`) satisfies it (`isr/irq.gyr`), and so does the CPU's `irq_set(n)`
  on either program's handle, which sets that byte (`isr/irq_cpu.gyr`:
  five raises a millisecond apart, five pulses). `irq wait N` and the
  handle's `irq(n)` and `irq_clear(n)` work as in a burst.
- A stream's FIFO that is empty (full) stalls the routine (`ST_IN`,
  `ST_OUT`): no compare until the task side gives it a word (takes one),
  which arms a step `SOON` (50 µs) on; the region the word begins reads
  its anchor then.

#### 17.11.4 The contract and the jitter

Inside a step the routine is the burst's: its pin events at their cycles
from the step's resume point, which `contract()` lists (an anchor at each
resume point) and `src/contract.c` counts again (§17.3, docs/stack.md
§11). Each event comes the interrupt's **latency** after its compare:
the interrupt's response, the handler's entry and the runtime up to the
routine (185 cycles on the ATmega328P), the same for every step, so the
timeline is shifted, not stretched. What varies is the **jitter**: the
instruction a sleeping or running core finishes first (a few cycles), and
any other interrupt that runs when the compare comes (it runs to its end
first) or a section that masks interrupts. The allowance in the minimum
is for that; gyr timing names the longest other interrupt of the image
against it:

```
isr mode: shortest gap 1666 cycles >= minimum 924 (a yield's round trip 700, the step's code, 160 for other interrupts)
jitter: each pin event comes its step's interrupt latency after its compare, up to 17 cycles later when the isr hal.timer.tick.overflow runs first (the allowance is 160)
```

(`, which it exceeds` past it; `has no bound on its cycles` for an
unbounded one). The contract's tolerance in isr mode is one tick of the
timer plus the allowance; `isr.sh` measures every edge of 17 frames
within 4.4 µs of its time on the ATmega328P (tolerance 10 µs), 0.7 µs on
the RP2040, 0.9 µs on the RP2350 (3.5 µs). Two programs in isr mode delay
each other by up to a step (some 650 cycles on AVR): on the ATmega328P a
receiver and a transmitter run together at 2400 baud (`isr/echo.gyr`),
on the RP2 parts at 9600.

#### 17.11.5 The runtime

`hal.avr.gyr` / `hal.arm.gyr`, behind the same handle (§17.4). A program
in isr mode has its place's block `1 + slot` (assign.gyr, from the table's
mark; a burst's is 0), so every runtime function's `B` says the mode and
its isr branch folds in; its state is the slot of `ISR`, a `#[sync]`
struct (docs/exec.md §14.7) the timer's interrupt may touch: the routine
state, the Image reference (AVR) or the routine and its table in SRAM
(Thumb), the step table in RAM, a clock per slot (when, anchor, the
compare armed, chunk and lead flags, the least lateness), the shared
flags and the full executor's waker slots. Tasks mask interrupts around
what they change.

| method | in isr mode |
|---|---|
| `load` | the state set up, the table copied, the routine's start run once (pins low, outputs); the compiler calls the engine's `loadedN()` for block N here (ir_lower.c, as `wantedN()` for a wait), which makes the program use `tick0` or `tick1` and so bind its handler |
| `start()` | running; a step `SOON` on |
| `stop()` | no step after the one that runs; the compare off |
| `restart()` | the compare off, the routine's start again, then a step `SOON` on |
| `push(v)` | waits for room (registered on the slot's push waker, `event.pending()`), puts the word, and lets a routine stalled on an empty FIFO go on; `try_push` gives false when full, never waits |
| `pop()` | waits for a word (the pop waker), takes it, lets a routine stalled on a full FIFO go on; `try_pop` gives None |
| `irq(n)` | waits for flag n of the shared byte (the irq waker), clears it, lets a routine at `irq wait n` go on |
| `irq_set(n)`, `irq_clear(n)` | flag n of the shared byte raised / cleared (interrupts masked), then a step soon for a routine that can go on |
| `set_clock(f)` | the step table rescaled (§17.11.7) |
| `.block()` forms | spin on the same conditions |

**The timer's interrupt** (`tick0`, `tick1`: `#[isr(TIMER1_COMPA)]` /
`TIMER1_COMPB` on AVR, `TIMER_IRQ_1` / `TIMER_IRQ_2` on the RP2 parts,
which bind only for a program in isr mode on their slot) calls
`isr_step<slot>()`: a chunk of a long wait arms the next chunk; else the
routine runs, the FIFO's and the flags' waiters are fired and the
executor woken when they changed, and a yield's slots give the next
compare: `ADV` moves the anchor on, `REGF` resets it (from `RAW`, or from
the compare after a stall), `NEXT` the compare from the anchor (or from
the step's own compare). A compare more than half the counter away goes
in chunks (`SPAN`: 32 767 ticks of Timer1). A compare the counter has
passed when it is set runs the step at once (the timeline kept); a
stall turns the compare off.

**The manifest's part** (docs/manifest.md §14): `CPU_TIMER_HZ` (ticks
a second, 0: none), `CPU_TIMER_COUNT` (the count register's address, which
the routine reads at a region's start), `CPU_TIMER_BITS` (16, 32), and
`#[isr_safe]` hooks per channel: `cpu_timer_now()`, `cpu_timer_on0/1()`
(the timer running, the channel's interrupt on), `cpu_timer_set0/1(at)`
(the compare at `at`, its flag cleared; whether the count is past it),
`cpu_timer_ack0/1()`, `cpu_timer_off0/1()`. The ATtiny85's are its 8-bit
Timer1's at clk/64 (8 µs ticks at 8 MHz; `CPU_TIMER_BITS` 8, so `SPAN` is
127 ticks and a step further off goes in chunks of 63; the routine's read
of the count is `lds r24, TCNT1 ; clr r25 ; nop`, as many cycles as the
16-bit read; docs/sim.md §8.3.2). The ATmega328P's are Timer1's
(the micro executor keeps Timer0; the hook that starts Timer1 sets an
enabled sleep to idle, the deepest mode whose clkIO counts Timer1, where
the executors choose power-down when no task waits for time), the RP2040's TIMER's alarms
1 and 2, the RP2350's TIMER0's (alarm 0 is the executors'). On the
ATtiny85 the isr state, 372 bytes, fits its 512 with a task and the
handler's stack: `t85/uart_tx.gyr` (1200 baud, 6667 cycles a bit, isr mode
by the rule) builds to 3724 bytes of flash, 378 of RAM and an 89-byte
stack, and `t85/uart_tx.run.sim` decodes `"t85 isr\n"` with the core
asleep 89 % of the time, every edge within 16 µs of its time from the
frame's start bit (a tick, 8 µs, and the allowance, 20 µs at 8 MHz).

**Budgeting.** Each program in isr mode takes its slot's compare: the
timers offer two channels to the engine on every part, as many as its
state slots, so the third program is refused by the slots already,
naming the two and their modes (`program 'c' needs a state slot of the
cpu engine, which runs 2 programs on this part, each in isr mode on a
compare of its own: 'a' (isr mode, compare 0), 'b' (isr mode, compare
1)`, `isr/err_three.gyr`).

#### 17.11.6 Tests

`test/program/cpu/isr/` (the ATmega328P at 16 MHz): `uart_tx.gyr` (the
dump: isr mode by the rule), `echo.gyr` (two programs in isr mode),
`rx.gyr` and `rx.run.sim` (a 4800-baud receiver in isr mode, bytes read
back from RAM), `rx9600.gyr` and `rx9600.run.sim` (at 9600 a burst by the
rule), `irq.gyr` and `irq.run.sim` (`wait irq` between two programs),
`timing.gyr` (gyr timing's mode and jitter lines), `stack.gyr` (gyr
stack with the handler and the routine), `err_three.gyr` (budgeting),
`err_forced/` (isr forced where it cannot be), `burst/` (burst forced),
`irq_cpu.gyr` and `.run.sim` (`wait irq` from the CPU's `irq_set`),
`clock_run.gyr` (set_clock, §17.11.7); `t85/uart_tx.gyr` and `.run.sim`
(the ATtiny85's Timer1);
`rp2040/` and `rp2350/` (`engine = "cpu"`): `uart_tx.gyr` and `echo/`.
**`isr.sh GYR ROOT [PART]`** (test/run.sh's `program:isr`,
`program:isr_rp2040`, `program:isr_rp2350`) runs `uart_tx.gyr` on PART's
simulator: the text decoded, every edge of 17 frames within the tolerance
of its time from the frame's start bit, the core asleep for a share of
the transmission (measured: 40 % on the ATmega328P at 16 MHz, where a
step costs some 650 of a bit's 1667 cycles; 94 % on the RP2040, 95 % on
the RP2350), the blink task's pin toggling every millisecond meanwhile,
and `gyr sim --profile` against gyr timing on all three parts (on the
RP2 parts the routine is a call of `tick0.fired`, docs/sim_cm.md §9.9);
then
`echo.gyr` with a script's UART on the receiver's pin, decoded back from
the transmitter's.

#### 17.11.7 set_clock

doc.pdf's handle has `set_clock()` on every part, and PIO's is its
divider (§14). The cpu engine's isr mode keeps every program-cycle
interval of the body as an entry of its step table, so it can rescale
them; what it cannot rescale is the engine's own code inside a step,
which runs at the core's clock. So each entry is kept as its two parts:
`Dt.te`, the program cycles it holds, and the rest, core cycles (the
region's lag less a statement's code before its event, a yield's
round trip, a poll period). The walk knows the program cycles every core
cycle count `c` holds (`Gen.cte`: at a constraint point `c` is the lag
plus `want(te)`, so `te − lag_te`; a yield, a join, a loop's back edge,
a counted loop's other passes carry it), and each entry is made with
them: a yield before an event `pte − lag_te`, a join `te − lag_te`, a
back edge the head's plus the pass's, a moving pass (`ADV`) the pass's,
a word loop's stall (`REGF`) minus the counter's; a lead, a poll and the
timer read none.

The table (§17.11.2) gains, when the Image has room for it (bit 14 of
the mark), each entry's program cycles (two halfwords, signed, from
`MAX_CODE − 1 − 2n − 2k`) and the lowest and highest program clock it
allows, two halfwords each below them: the highest keeps every gap at
least the isr minimum and a pin waited for polled twice before the event
after it (`gap_te × F_CPU / min`, `pmin_te × F_CPU / 2P`); the lowest
keeps every entry within the timer's count (2^22 ticks). The runtime's
`set_clock(f)` clamps f to them, as PIO's clamps to its divider, and
rewrites the table in RAM with interrupts masked: entry k is its
lowering's value plus `te_k × (t(f) − t(clock))`, t the ticks of a
program cycle in 1/(256 × 65536). The next step is the first at the new
clock, from the region's anchor: a region in progress has its events
after it at the new offsets; a program sets its clock between words, as
`clock.gyr` does.

A burst's routine is cycle-counted code at the core's clock: nothing can
rescale it, so `set_clock` on a program that runs as a burst is refused
at the call by the engine's `check_call` (§10.1): `program 'ws2812' runs
as a burst on the cpu engine: its timing is cycle-counted code fixed
when the body is lowered, which set_clock cannot rescale (isr mode
rescales its step table, docs/program.md §17.11.7)` (`m328p/err_clock.gyr`);
so is one in isr mode whose routine and table leave no room for the
rescaling's part (`… which leaves no room for the table set_clock
rescales (MAX_CODE)`). `compare.sh` measures it against PIO (§17.9).
