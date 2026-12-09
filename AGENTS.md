# AGENTS.md

Gyr compiler (`src/`), standard library (`std/`), tools (`tools/`), and tests (`test/`).
Docs: `docs/concept.md`, `docs/toolchain.md`, `docs/stdlib.md`, `docs/targets.md`.

## Commands

```sh
meson setup build && meson compile -C build                       # release (-O2, asserts on)
meson setup build-debug --buildtype=debug -Db_sanitize=address,undefined && meson compile -C build-debug
./test/run.sh                                                     # full suite (or: meson test -C build)
DEBUG=1 OUT=build-sh-debug ./test/run.sh                          # full suite under ASan + UBSan + IR verifier
./test/run.sh test/<dir>                                          # subset of golden tests (UPDATE=1 rewrites .expected)
./test/run.sh gui game gfx                                        # named groups only (gui = gui and gyr_test:gui; unit = every unit:*)
SHARD=2/4 DEBUG=1 OUT=build-sh-debug ./test/run.sh                # one of N parts of the suite (CI's DEBUG=1 job runs four)
build/gyr test std                                                # run standard library #[test] suites
test/fmt.sh                                                       # check .gyr formatting (FIX=1 test/fmt.sh formats in place)
./test/coverage.sh                                                # line coverage (floors: 90% src/ total, 70% per file; never lower)
```

## Compiler rules

- **C11 and libc only.** Build tools are Meson (>= 1.1) and Ninja; compiler code uses only C11 and POSIX (`vendor/` holds declared external blobs not linked into `gyr`). Keep `-Werror` clean on gcc and clang in release and `DEBUG=1` builds.
- **Arena allocation.** Passes allocate from an arena (`src/arena.h`) instead of pairing `malloc`/`free`. Only core infrastructure (arena, `intern.c`, file I/O, `lsp.c`/`json.c`) uses the libc allocator.
- **Bounded limits.** Recursion follows AST depth, bounded by `MAX_DEPTH` in `src/parse.c` (including loop-built chains). Fixed tables use explicit `*_MAX*` caps and emit an error naming the limit.
- **Keep asserts on.** Never define `NDEBUG`.
- **Collect errors.** Report diagnostics via `error_at`, `warning_at`, and `note_at` (`src/diag.h`, capped at 20 errors) rather than aborting on the first error.
- **Text dumps.** Every pass supports text dumps (`gyr lex`, `parse --ast`, `check`, `ir`, `size`, `build --asm`, etc.) so golden tests can diff them.

## Testing rules

- **Golden cases** (`test/**/*.gyr`, `test/**/*.sim`): line 1 declares the command (`// gyr: ...` or `# gyr: ...`); `test/golden.sh` diffs stdout, stderr, and exit code against `<case>.expected`. Annotate expected errors inline (`// error@+1: msg`, or `# // error@+0: msg` in `.sim`).
- **Round-trip.** Every `.gyr` test outside `lex`/`parse`/`fmt` syntax-error cases must parse, format, and re-parse to the same AST.
- **Unit tests** live in `test/unit/test_*.c` (using `test/unit/check.h`); register new ones in `meson.build` (`unit_tests`) and `test/run.sh`.
- **Clean scripts.** Write scripts in POSIX `sh`. Wrap background processes and IPC peers with `test/timeout.sh` (`bounded`/`reap`) so failures do not hang. Build into temp dirs or `/dev/null` so `./test/run.sh` leaves `git status` clean.
- **Parallel runs.** `./test/run.sh` runs its groups and the golden cases on `JOBS` workers at once (default: the processor count; `JOBS=1` runs serially). Tests must not share fixed paths, ports or files they write: use `mktemp -d` and per-process names (as `test/os/http` picks its port).
- **Before finishing.** Run `FIX=1 test/fmt.sh` after editing `.gyr` files, add a regression test for every bug fix, and verify with passing commands.
