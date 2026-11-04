# Working in the Mote tree

For anyone, human or agent, writing code here. The language is described
in the concept document; the Phase 1 implementation plan says what gets
built and in what order, and what "done" means for each task. This file
is the short version of the rules both of them set.

## Commands

| what | command |
|---|---|
| build `./mote` (`-O2`, asserts on) | `./build.sh` |
| debug build with ASan + UBSan | `DEBUG=1 ./build.sh` |
| the whole suite (builds into `build-sh/`) | `./test/run.sh` |
| the suite under the sanitizers | `DEBUG=1 OUT=build-sh-debug ./test/run.sh` |
| golden cases under one path | `./test/run.sh test/roots` |
| the IR of a program, verified | `./mote ir --verify FILE` |
| what each whole-program pass did | `./mote ir -v FILE` (`--after reach`, `mono`, …, `flatten`, `async`, `inline`) |
| why a function is kept / which checks remain / every trap site and `.block()` | `./mote size --why FN FILE`, `./mote size --checks FILE`, `./mote size --traps FILE` |
| the state size and slots of every task | `./mote size --tasks FILE` |
| build an Intel HEX image and print the one-line bar of flash, RAM and stack (and with `--debug` the write hook's side table; `--sim`: an image for the simulator, whose `fn main` may return) | `./mote build FILE --target attiny85 [-o OUT.hex] [--debug] [--sim]` |
| the image as a listing (avr-objdump syntax, frames, loops, IR blocks) | `./mote build FILE --target attiny85 --asm [--debug]` |
| the per-function and per-static byte table | `./mote size FILE --target attiny85` (`-v`: the backend's report) |
| build a program and run it on the simulator | `./mote sim PROG.mt [SCRIPT.sim] [--until 50ms] [--vcd FILE]` |
| run an image on the simulator | `./mote sim PROG.hex [SCRIPT.sim] [--until 50ms] [--vcd FILE]` |
| every instruction it executes / its disassembly | `./mote sim PROG.hex --trace`, `./mote sim --disasm PROG.hex` |
| the worst-case stack of main and each ISR, and the path to it | `./mote stack FILE --target attiny85` |
| the cycles of every function (exact, best..worst or unbounded), ISR budgets | `./mote timing [FN] FILE --target attiny85` (`--strict-timing`: over budget is an error) |
| time every call in the simulator, checked against `mote timing` and `mote stack` | `./mote sim PROG.mt --profile` |
| reassemble the simulator test programs (needs avr-binutils; not in the suite) | `test/sim/assemble.sh` |
| adopt new output on purpose | `UPDATE=1 ./test/run.sh` (then read the diff) |
| coverage with enforced floors | `./test/coverage.sh` |
| Mote against avr-gcc on five programs: the blink gate (≤ 120 bytes) and ≤ 1.10 × avr-gcc -Os | `bench/size.sh` (`UPDATE=1` rewrites `bench/sizes.txt`; `AVR_GCC=…`; without avr-gcc the C column comes from the table) |
| fuzz the lexer / parser / checker / middle end / backend | `CMD=lex ./test/fuzz_lex.sh 60` (or `parse`, `check`, `ir`; `CMD=build ARGS="--target attiny85 --asm"`) |
| fuzz `from_bytes` and `Framed` inside the simulator, a new seed per run | `./test/fuzz_bytes.sh 60` (`SEED=a,b,c` for one seed) |

CI (`.github/workflows/ci.yml`) runs those same scripts and nothing else,
one per job. `ci-finished` is the only required check. `meson.build` is
still there as a convenience, but the scripts are what CI runs and what
counts.

## Ground rules

- **libc only.** No third-party code, no dependency beyond a C11 compiler
  and POSIX. The build must stay clean with `-Werror` under gcc and clang,
  in both normal and `DEBUG=1` mode.
- **One arena per compilation.** Passes allocate from an arena
  (`src/arena.h`) and never pair `malloc` and `free`: a pass's own tables
  live in an arena it frees when it ends, a list that grows doubles in
  its arena, and a table that cannot grow has a limit. Only the
  infrastructure under the passes uses the C library's allocator: the
  arena itself, the string table (`intern.c`), and file and directory I/O
  (`diag.c`, `module.c`, `comptime_io.c`, `driver.c`).
- **Bounded recursion.** Recursion goes no deeper than the AST, and the
  parser bounds the AST: every nesting level, and every link of a postfix
  or operator chain, counts against `MAX_DEPTH` in `src/parse.c`. A
  construct the parser builds in a loop still has to count its depth.
- **Fixed limits, clear errors.** Tables have explicit limits (`*_MAX*`
  defines), and hitting one is an error that names the limit.
- **Every pass dumps text.** A pass takes an input, produces an output, and
  can print that output (`mote lex`, `mote parse --ast`, `mote check
  --layout/--roots/--comptime/--manifest`, `mote ir [--after STAGE]`,
  with `-v` each whole-program pass's report, `mote size
  --why/--checks/--traps/--tasks`, `mote sim` with its report, `--trace`,
  `--vcd -` and `--disasm`, `mote build --asm [--debug]` (the backend's
  listing and side table), plain `mote size`, `mote size -v`, `mote
  stack`, `mote timing [FN]` and `mote sim --profile`).
  The golden tests diff those dumps.
- **`assert` stays on in release builds.** Never define `NDEBUG`.
- **Errors are collected, not fatal** (`error_at`, `note_at` in
  `src/diag.h`, capped at 20). Each pass decides whether to go on. A
  `warning_at` is printed the same way and does not count as an error.

## Specs come first

`docs/roots.md`, `docs/comptime.md` and `docs/manifest.md` are the specs of
`src/roots.c`, `src/comptime.c` and `src/manifest.c`; `docs/calls.md` is the
spec of `src/calls.c` (the front end's call graph: ISR safety and
recursion); `docs/ir.md` is the
spec of `src/ir.c` and `src/ir_lower.c`; `docs/passes.md` is the spec of
`src/opt.c` (the whole-program passes and `mote size --why/--checks/--traps`)
and of `src/inline.c` (stages `flatten` and `inline`: inlining, the
awaited leaf waits copied into their tasks, slots to registers, the
clean-up, §9);
`docs/async.md` is the spec of `src/async.c` (async lowering and `mote
size --tasks`); `docs/sim.md` is the spec of `src/sim_avr.c` (the AVR
decoder and its cycle table, the ATtiny85 simulator, `mote sim` and its
file formats); `docs/avr.md` is the spec of `src/avr.c`, `src/avr_ra.c`,
`src/avr_rt.c` and `src/avr_out.c` (the AVR backend: instruction
selection, register allocation, the runtime, the image and its records,
the side table, `mote build` and plain `mote size`); `docs/stack.md` is
the spec of `src/stack.c` (the worst-case stack and cycle analysis:
`mote stack`, `mote timing`, ISR budgets, recursion bounds, and what
`mote sim` checks against them); `docs/exec.md` is the spec of the micro
executor, `std/exec/micro`, and the HAL it needs (`hal.timer`,
`hal.gpio`'s `edge`, `hal.pcint`, `hal.power`, `hal.cpu`), with the
compiler support each piece has in the specs above (`#[intrinsic]`,
defaults, borrowed arguments, unit ratios, `#[sense]`, the boot record,
`#[trap]`); `docs/bytes.md` is the spec of `std.bytes`
(`std/bytes/bytes.mt`: `to_bytes`, `from_bytes`, varint coding, COBS +
CRC-8 framing, `hal.traits.UartRx`) and of the compiler support it rests
on (`q<I,F>`, the varint value, relative links, `Pool(T, N)`, value generics, calls
through a trait bound, the verifier `from_bytes` is made from), with the
IR's part in `docs/ir.md`. When the code and its spec disagree, the code is wrong,
or the spec is changed first, in the same commit.

## Tests

- **Golden cases** are `test/**/*.mt` and `test/**/*.sim`. The first line
  names the command, as in `// mote: check --comptime`, or for a
  simulator script `# mote: sim prog.hex --vcd -` (the case itself is
  passed last, so it is the script). The runner (`test/golden.sh`, POSIX
  sh, like every script in the tree) runs it from the case's directory
  and compares stdout, stderr and the exit code with `<case>.expected`.
- **Expected errors** are annotated in the source:
  `// error@+1: message` (or an absolute line). The runner requires
  exactly those errors on those lines, and no others. In a `.sim` script
  the annotation goes in a comment: `# // error@+0: message`.
- **Simulator tests** (`test/sim/`, docs/sim.md §11): `isa.txt` is the
  table of single-instruction tests `test_sim` runs, with expected values
  worked out from the instruction set manual, never copied from the
  simulator; the `.sim` cases run the `.hex` programs beside them, whose
  assembly source (`.s`) is committed too and assembled with
  `test/sim/assemble.sh`. Nothing in the suite needs avr-binutils: commit
  the `.hex`. A case that states timing should say in its comment how
  the cycles were worked out, and assert them with `expect`.
- **Round trip.** Every `.mt` file in `test/` that is not a syntax error
  case (a `lex` or `parse` test with error annotations) must parse, print
  and parse again to the same tree. So a semantic test must be
  syntactically valid.
- **Type tests** (`test/types/`) are named `ok_*` (must pass) or `err_*`
  (exactly one annotated error). Keep the two halves balanced.
- **IR tests** (`test/ir/`) are `mote ir --verify` dumps; `test_ir` fails
  if some opcode or intrinsic appears in none of them, and
  `test/ir_corpus.sh` lowers every accepted `check` case of the suite.
- **Unit tests** are `test/unit/test_*.c`, using `test/unit/check.h`.
  `test/run.sh` builds every one of them; give a new one its arguments in
  `test/run.sh`.
- **Coverage floors** are in `test/coverage.sh`: at least 90 % of the lines
  in `src/` as a whole and at least 70 % in every file. Raise them as the
  suite grows; never lower them.

## Done

A task is finished when a command exits 0, or a script measures a number
and commits it. "I ran it and it looked right" is not done. When you fix a
bug, add the golden case that would have caught it.
