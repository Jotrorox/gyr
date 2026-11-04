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
| what each whole-program pass did | `./mote ir -v FILE` (`--after reach`, `mono`, …) |
| why a function is kept / which checks remain | `./mote size --why FN FILE`, `./mote size --checks FILE` |
| the state size and slots of every task | `./mote size --tasks FILE` |
| adopt new output on purpose | `UPDATE=1 ./test/run.sh` (then read the diff) |
| coverage with enforced floors | `./test/coverage.sh` |
| fuzz the lexer / parser / checker / middle end | `CMD=lex ./test/fuzz_lex.sh 60` (or `parse`, `check`, `ir`) |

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
  --why/--checks/--tasks`).
  The golden tests diff those dumps.
- **`assert` stays on in release builds.** Never define `NDEBUG`.
- **Errors are collected, not fatal** (`error_at`, `note_at` in
  `src/diag.h`, capped at 20). Each pass decides whether to go on. A
  `warning_at` is printed the same way and does not count as an error.

## Specs come first

`docs/roots.md`, `docs/comptime.md` and `docs/manifest.md` are the specs of
`src/roots.c`, `src/comptime.c` and `src/manifest.c`; `docs/ir.md` is the
spec of `src/ir.c` and `src/ir_lower.c`; `docs/passes.md` is the spec of
`src/opt.c` (the whole-program passes and `mote size --why/--checks`);
`docs/async.md` is the spec of `src/async.c` (async lowering and `mote
size --tasks`). When the code and its spec disagree, the code is wrong,
or the spec is changed first, in the same commit.

## Tests

- **Golden cases** are `test/**/*.mt`. The first line names the command,
  as in `// mote: check --comptime`. The runner (`test/golden.sh`, POSIX
  sh, like every script in the tree) runs it from the case's directory
  and compares stdout, stderr and the exit code with `<case>.expected`.
- **Expected errors** are annotated in the source:
  `// error@+1: message` (or an absolute line). The runner requires
  exactly those errors on those lines, and no others.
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
- **Coverage floors** are in `test/coverage.sh`: at least 85 % of the lines
  in `src/` as a whole and at least 70 % in every file. Raise them as the
  suite grows; never lower them.

## Done

A task is finished when a command exits 0, or a script measures a number
and commits it. "I ran it and it looked right" is not done. When you fix a
bug, add the golden case that would have caught it.
