# mote test, mote check, mote fmt — the specification of the tools of task 22

This file is the spec of three commands (task 22, part 1): `mote test`
(`cmd_test` in `src/driver.c`, with std's `std/test/test.mt` and
`hal.traits.I2cBus`), `mote check` (`cmd_check`, and what makes it fast),
and `mote fmt` (`cmd_fmt` in `src/driver.c` and the source-layout mode of
the printer, `ast_format` in `src/print.c`). The compiler support `mote
test` rests on is specified where it lives: the built-in `assert` and the
intrinsics `test_case`/`test_verdict` in docs/ir.md §4, the test block,
the trap of `assert` and the trap sites in docs/avr.md §2 and §7. The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

The plan (task 22): "`mote test` compiles every `#[test]` function in a
project into one test image per target, runs it in the simulator, and
reports pass/fail per function from a one-byte result the test harness
writes to a reserved SRAM address, which the simulator reads; a test may
take a `&mut impl I2cBus` and gets `std.test.MockI2c`, a scripted bus that
records transactions and replays responses. `mote check` is the front end
through task 8 without codegen; it must be fast enough to run on every
save, which it will be in Phase 1 by construction. `mote fmt` is the
pretty-printer from task 5 with a fixed style and a `--check` mode for
CI." doc.pdf: "mote test — Runs #[test] functions: in the simulator for
parts, natively and in parallel for hosts, on hardware with --on-device";
"mote fmt, mote check … — Formatter, fast type-check without codegen";
"mote check ≤ 300 ms"; the driver layout's "tests/sim.mt runs in `mote
test` against a mock I2cBus".

## 1. Phase 1's part of doc.pdf's `mote test`

Parts only, in the simulator. `--on-device` (tests on hardware) and a
host target (`--host`) are refused with an error that says they are not
in Phase 1 (exit 2): there is no host backend and no on-device runner.

## 2. `mote test`

    mote test [PATH…] [--target NAME] [--until TIME] [--std DIR]

### 2.1 What it runs

- A **directory** runs every *test directory* at or below it: a directory
  named `tests` that holds `.mt` files, found in path order, at most
  `TEST_MAX_DEPTH` = 16 levels down and `TEST_MAX_ROOTS` = 64 of them
  (each limit is an error naming it). The `.mt` files of one test
  directory are the root module of one program, so one image: doc.pdf's
  `drivers/sht40/tests/sim.mt` is one, and so are the standard library's
  own, `std/<module>/tests/` (`std/bytes/tests`, `std/crc16/tests`,
  `std/fmt/tests`, `std/test/tests`, `std/drivers/sht40/tests`, and
  `std/collections/tests`, the built-in `Pool`'s, docs/bytes.md §5.2;
  `std/net/tests`, the TCP/IP stack's on the RP2350, docs/net.md §10). A
  directory with no test directory is an error. With no PATH, it is the current directory.
- **Files** given are together the root module of one more image (the
  golden cases of `test/testing/` are single files).

Every function of the root module marked `#[test]` is a test, at most
`TEST_MAX` = 250 per image (the selected test is a byte). A test is
- `fn NAME()`: no parameters, no result; or
- `fn NAME<B: I2cBus>(bus: &mut B)` with the attribute `#[test(i2c =
  SCRIPT)]`: the test takes the bus it talks to, and the harness passes a
  `std.test.MockI2c` that replays `SCRIPT` (§2.5).

Anything else is an error at the function, before anything is built: an
`async` test (a test is a plain fn, which calls async code with
`.block()`), one that returns a value (a test fails by `assert` or a
trap), other parameters, a generic without the bus, a bus test without
`i2c = SCRIPT`, an argument on a test without a bus, `#[test]` on
something that is not a fn. The plan's `&mut impl I2cBus` is written with
a generic, since Phase 1 has no `impl` (a reserved word; static dispatch
through a bound, docs/bytes.md §6.1): it is the same instance per type.

The target is `--target`, else `[target] device` of mote.toml, else the
ATtiny85, the CLI's default part (as `mote sim`). The image is one for
the simulator (`--sim`, docs/avr.md §3), behind no bootloader whatever
`[flash] programmer` says.

### 2.2 The image: the harness and the test block

`mote test` adds one file to the root module before it is resolved, the
**harness**, shown in diagnostics as `(mote test harness)`; for tests
`adds` and `reads` (the second with `#[test(i2c = READ)]`):

```
// mote test's harness (docs/tools.md §2.2)
use std.test as mote_test__

fn main() {
    match mote_test__.begin() {
        0 => adds(),
        1 => {
            var bus__ = mote_test__.mock_i2c(READ)
            reads(&mut bus__)
            mote_test__.finish(&bus__)
        },
        _ => {},
    }
    mote_test__.pass()
}
```

So a test directory declares no `fn main` (it would be a duplicate). The
program is checked and built like any other (`program.test_image` set),
and the image keeps the **test block** (docs/avr.md §2): two bytes below
the manifest's reserved bytes (`DEVICE.reserved`, docs/manifest.md §4),
which the stack and the statics never reach because the image's
`reserved` counts them: on the ATtiny85 (RAMEND `0x025F`, 2 reserved
bytes for the trap word)

| address | what |
|---|---|
| `0x025E`–`0x025F` | the trap word (docs/avr.md §7) |
| `0x025D` | the **verdict**, `RAMEND − DEVICE.reserved` |
| `0x025C` | the **selected test**, one below |

std.test's built-ins reach them (docs/ir.md §4): `test_case()` reads the
selected test, `test_verdict(v)` writes the verdict. The verdict byte:

| value | meaning |
|---|---|
| `0x00` | the test never started (the run never reached `begin()`) |
| `0x01` `RUNNING` | `begin()` ran: the test started and has not returned |
| `0x02` `PASSED` | `pass()` ran: the test returned |
| `0x40 \| n` `LEFT_OVER` | MockI2c: the test returned after `n` transactions, with steps of the script left |
| `0x80 \| n` `MISMATCH` | MockI2c: transaction `n` (from 0) is not the script's next step |

### 2.3 A run, and `assert`

Each test is a run of its own, from power-on: the simulator is made from
the manifest (docs/sim.md §2), the image loaded, the selected test written
to its byte (the startup clears `.bss` and copies `.data`, and leaves the
test block alone), and the core run until one of
- `break`: `main` returned (docs/avr.md §3);
- a **watchdog reset**: the test trapped. The trap handler writes the
  trap word and starts the watchdog (docs/avr.md §7); the run stops at
  the reset, so the test runs once;
- the **cycle limit**: 1 s of the part's clock (1 000 000 cycles at the
  factory 1 MHz), or `--until TIME` (docs/sim.md §7). A test that loops
  forever gets a verdict too;
- a simulator error (docs/sim.md §6), which is also reported as one.

A trap or a hang in one test does not touch the others: every test of
the image gets a verdict.

**`assert(c)`** is a built-in (doc.pdf mentions "an assert on a slice
length"): `c` is a `bool`, the call is a statement of type `()`, and a
false `c` traps with the IR reason `assert` at the call (docs/ir.md §4).
It is not test-only: in a program it is a trap like any other. Under
`comptime` a false `c` is an error at the assert ("assertion failed").

### 2.4 Verdicts and the report

After the run: a `break` with the verdict `PASSED` and no reset is a
pass. Otherwise the test failed, and why, in this order:

1. a verdict of `0x40` or more: the MockI2c's message (§2.5);
2. a reset: the trap word's word address is looked up in the image's
   trap sites (docs/avr.md §7): `assertion failed at FILE:LINE:COL` for
   an `assert`, `trap REASON at FILE:LINE:COL` for any other check (an
   overflow in the code under test names that code's line); a word with
   no site says `trap REASON at 0xADDR`;
3. the cycle limit: `no verdict in N cycles (T ms): a hang, or give it
   more with --until`;
4. a simulator error, or a `break` without `PASSED`.

The report goes to stdout, one block per image:

```
test      std/crc16/tests (attiny85, 5 tests, 1071 bytes of flash)
ok        ccitt_false_check_value      510 cycles
FAIL      xmodem_check_value           assertion failed at std/crc16/tests/crc16.mt:16:5
result    4 passed, 1 failed
```

`ok` lines give the executed cycles of the run (startup included). Each
failure is also an error at its most precise place: the `assert` or the
check (`assertion failed in test NAME`, `trap overflow in test NAME`), or
the test's name (`test NAME: …`); in a build with guards, a guard hit is
`guard trap: KIND in 'REGION' (row N) at ADDR` at the test's name
(docs/security.md §6, `test/security/test_guard.mt`). A root without tests says `no #[test]
functions`. Exit 0 when every test passed, 1 when one failed or the
program had errors, 2 for a bad command line or an unreadable input.

### 2.5 `std.test.MockI2c` and `hal.traits.I2cBus`

`hal.traits.I2cBus` (doc.pdf: "Hardware buses via traits: SpiBus,
I2cBus, UartTx / UartRx … one async trait on every tier"; the SHT40
driver "requires only hal.I2cBus"):

```
pub enum I2cError { Nack }

pub trait I2cBus {
    async fn write(&mut self, addr: u8, data: &[u8]) -> Result<(), I2cError>
    async fn read(&mut self, addr: u8, buf: &mut [u8]) -> Result<(), I2cError>
    async fn write_read(&mut self, addr: u8, data: &[u8], buf: &mut [u8]) -> Result<(), I2cError>
}
```

`addr` is the 7-bit address, not shifted. `Nack` is the device not
acknowledging its address or a byte written. `write_read` is a write and
a read with a repeated start between them. A Tier 0 bus completes each
transaction before its first poll returns, so `.block()` is the plain
call (docs/async.md §10).

`MockI2c<n>` (doc.pdf: "a scripted bus that records transactions and
replays responses") implements it from a script, a `[u8; n]` of steps:

| step | bytes | the test must |
|---|---|---|
| `test.W` | `W, addr, k, b1 … bk` | write exactly these `k` bytes to `addr` |
| `test.R` | `R, addr, k, b1 … bk` | read `k` bytes from `addr`; it gets `b1 … bk` |
| `test.NACK` | `NACK, addr` | make its next transaction to `addr`; that one gets `Err(I2cError.Nack)` |

`write_read` is a `W` step and an `R` step. A transaction that is not the
next step (another kind, address, length or written byte, or past the
end) sets the verdict `MISMATCH | n` and traps, which stops the test; the
harness's `finish(&bus)` after the test sets `LEFT_OVER | n` and traps
when steps are left. The mock **records** what the test did, in the
script's encoding, in `log` (as much as fits `n` bytes), with
`at.logged` bytes and `at.count` transactions, which a test can read. Only
the four methods are instances of `n`; the work is done on slices
(`put_write`, `get_read`), once per image.

How a test gets one: from the harness, which makes it from the script
its attribute names (`var bus = mock_i2c(SCRIPT)`, the constant's length
is `n`, docs/bytes.md §6.2) and passes `&mut bus`. A test without a bus
may make one itself (`test.mock_i2c(SCRIPT)`) and call `test.finish`.

### 2.6 Where it runs

`./test/run.sh` runs `mote test std` as one of its suites
(`mote_test:std`), so every CI job that runs the suite runs the standard
library's tests, the SHT40 driver's among them
(`std/drivers/sht40/tests`, docs/drivers.md §3). Golden cases of the command are in `test/testing/`
(their first line is `// mote: test …`).

**On a Cortex-M part** (`--target rp2040`, or a test directory's
mote.toml naming one): the image is the Thumb backend's for the simulator
(docs/thumb.md §7: the verdict at `stacks[0] − 12`, the selected test at
`− 16`), each test a run of the Cortex-M simulator from power-on (the
machine of the manifest, docs/sim_rp2.md §2) until the `bkpt` of a
returning main, the SYSRESETREQ a trap makes, or the limit (1 s of the
part's clock). A trap is found by the trap word's halfword offset of the
faulting `bl` from the image's start, modulo 4096 (docs/thumb.md §7).
`./test/run.sh` runs `mote test std --target rp2040`
(`mote_test:std_rp2040`): every test of the standard library on the
RP2040 (bytes, collections, crc16, fmt, test, the drivers, and the HAL's
own: `std/hal/{gpio,timer,uart,pcint,power}/tests/`, whose mote.toml
names the RP2040, so plain `mote test std` runs them there too).

### 2.6.1 Core blocks

A test image is one program, core 0's: the harness is its main. A test
file with a core block is refused (`mote test runs one program, core 0's:
a test file has no core block …`, docs/cores.md §9;
test/testing/err_core.mt); a core's functions are tested from `#[test]`
fns. `std/sync/tests` runs the ring Spsc, the shared Channel and the
shared Watch on one core. This stays so (task 36 decided it with the
executor per core in hand): a test runs a function to its verdict and the
harness reads one verdict word from core 0's reserved words, so a second
program running beside it could only make the verdict depend on how the
two cores interleave; what two cores do together is tested by golden
simulator cases with their scripts (test/cores/), which see both cores'
pins, their sleep and their reports.

### 2.7 Limits

`TEST_MAX` = 250 tests per image, `TEST_MAX_ROOTS` = 64 test directories
per run, `TEST_MAX_DEPTH` = 16 directories below a PATH. A trap is found
by its word address modulo 4096 words (docs/avr.md §7): on a part above
8 KiB two trap calls 8 KiB apart would be one; the first is named.

## 3. `mote check`

`mote check` runs the front end (`front_end` in `src/driver.c`): it loads
the program and the modules it uses, resolves names, type-checks
(`types_check`), infers roots (`roots_check`, task 8), runs the comptime
interpreter (task 9, which writes `mote.lock`) and checks the program
against the device manifest (task 10) and its call graph (`calls_check`,
docs/calls.md), each stage only when the one before reported nothing. It
lowers nothing: no IR (docs/ir.md), no pass, no backend, no image. So it
is the plan's "front end through task 8 without codegen", with the
checks of tasks 9 and 10 that are also front-end errors (a constant that
does not evaluate, a register written that the manifest says is
read-only): an editor running it on every save sees every error `mote
build` would report before code generation. `mote lsp` runs the same front
end on the editor's buffers after every change (docs/lsp.md §4).

**Speed.** `bench/check.sh` measures it, the median of 5 batches of 10
runs (`time -p`, so 1 ms per run of resolution), on the hardware
acceptance program (`test/hw/attiny85/accept`) and, for each part with a
manifest, on a program that uses every module of `std/` (an upper bound
for what any program of the tree loads), and fails above 300 ms (doc.pdf:
"mote check ≤ 300 ms"; `LIMIT_MS`). The CI job `check-speed` runs it;
`UPDATE=1 bench/check.sh` writes the numbers to `bench/check.txt`; a
program that does not check, or a row without a time, fails it too (a
module that names one part's registers must `use hal.devices.PART`, so
the program of another part leaves it out; a module that names a
capability, `pub const REQUIRES: Str = "dma"` (docs/dma.md §7), is left
out of a part whose CAPS lacks it). They are tens of milliseconds at most
(55 for the RP2040's, which loads the PIO engine, the cpu engine and DMA):
programs are small and every stage is linear in them, which is the
plan's "by construction".

## 4. `mote fmt`

    mote fmt PATH… [--check]
    mote fmt FILE -o -

formats each file given, and every `.mt` file under each directory given
(path order, at most `FMT_MAX_DEPTH` = 16 levels, dot files skipped), in
place. `--check` changes nothing: it prints the path of each file that is
not formatted on stdout, says how many on stderr, and exits 1 when there
is one. `-o -` prints the one file given, formatted, on stdout (the
golden cases of `test/format/`). A file with a syntax error is reported
and left alone (exit 1).

### 4.1 The style

`mote fmt` is the printer of task 5 (`src/print.c`, the round trip of
`mote parse`) in a mode that takes the source's layout (`ast_format`).
The canonical printer decides every line break itself; the formatter
keeps the author's, so formatting a file the tree already writes this way
changes nothing, and lines do not move (the golden suite's line numbers
and `// error@` annotations stay right). Its one style:

- **Indentation**: four spaces per level: a block, a brace list, and the
  continuation of a broken list or expression. No tabs.
- **Spacing inside a line**: the printer's: one space around binary
  operators, `=`, `=>` and `->`, after `,` and `:`, inside `{ a, b }`
  and `{ stmt }`, none inside `( )`, `[ ]`, `< >` and `.{ }`; parentheses
  are kept as written; literals are printed from their source text.
- **Line breaks** are the source's, where the grammar has a list or an
  operator: every element of a delimited list (statements, items, fields,
  variants, arms, arguments, parameters, array and tuple elements, struct
  literal fields, use groups, generic arguments) starts a line exactly
  when it does in the source, one level in; a closer on a line of its own
  stays there, at the opener's level, and the element before it gets a
  comma. A break after a binary operator, `=` (a binding or an
  assignment), `=>` and before `->` is kept, one level in. A block on one
  line stays on one line; statements on one line stay there, separated by
  `; `, and a `;` that ends a line goes. Nothing else breaks, and nothing
  is reflowed: no line limit.
- **Commas**: between the elements of a list; after the last only when
  its closer is on a line of its own, or in a one-element tuple. An arm
  whose body is a block ends its line without a comma.
- **Blank lines**: one where the source has one or more, between items,
  statements, fields or arms and around comments; none at the top of a
  file, right after an opening delimiter or right before a closer.
- **Comments** are kept, each after the same code as before: a comment
  on a line of its own stays on its own line, at the indentation of what
  follows it (or of the list's elements, before a closer); a comment
  after code stays after it on that line, at its source column when the
  code ends before that column (comments aligned by hand stay aligned),
  else one space after the code. Trailing white space is removed.
- **Kept as written**: a range of bit fields (`pb0..pb5: 1`, which the
  parser expands, docs/manifest.md §2), the body of `program`, `shader`
  and `core` items, string and number literals.
- A file ends with one newline.

**Comments with no place.** A comment inside an expression where the
grammar has no list and no operator break (after a `.` that continues a
line) cannot be put back: `mote fmt` reports it at the comment and leaves
the file as it is, rather than drop it.

### 4.2 What it checks before it writes

Each formatted text is parsed again and must give the same tree
(`ast_dump`, spans not compared), every comment must follow the same
token (commas and semicolons not counted), and formatting the text again must change
nothing. A failure is a bug of the formatter, like a failed IR verifier:
`mote: internal error: fmt: …` and an abort, before anything is written.
`test/fuzz_lex.sh` with `CMD=fmt ARGS="-o -"` feeds it mutated files
under the sanitizers (a CI fuzz job).

### 4.3 The tree

`test/fmt.sh` runs `mote fmt --check` over every `.mt` file under
`std/`, `bench/`, `test/`, `examples/` and `drivers/` (those that exist),
and `FIX=1 test/fmt.sh` formats them; the CI job `fmt` runs it. One rule
leaves files out, not a list: a golden case whose directive runs the
lexer, the parser or the formatter (first line `// mote: lex`, `// mote:
parse` or `// mote: fmt`) is input text for the tool it tests, oddly laid
out or broken on purpose.

Formatting the tree when `mote fmt` came in changed 13 of its files (the
golden suite passed unchanged, no line moved): the continuation lines of
the `wake_on` lists of five device manifests (aligned under their `[`,
now one level in), `q<8,8>` written without its space in seven test
programs, and the hand-aligned `=>` of one select (`test/exec/conc.mt`).

### 4.4 Tests

`test/format/`: `layout.mt` (every rule of §4.1 on a file laid out badly
on purpose; its golden is the formatted text), `check.mt` and `clean.mt`
(`--check` on an unformatted and a formatted file), `lost.mt` (a comment
with no place), `err_syntax.mt`, `err_output.mt`; the whole tree through
`test/fmt.sh`.
