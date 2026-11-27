# The cache

Phase 4 task 86. `src/cache.h` and `src/cache.c` are a content-addressed
store under `.mote/cache/`; the root pass (`src/roots.c` §7, docs/roots.md)
is what uses it: each module's root summaries, the specialisations its calls
make and its report round's events are cached under a key made of exactly
what that analysis reads, so a rebuild analyses only the modules whose key
changed. §7 is the build-time gates the task set and what was measured;
§8 is the speed work that met them, most of it outside the cache.

## 1. On, off, where

The cache is **on** for a project (a directory with a `mote.toml`), in its
`.mote/cache/` (`.mote/` is ignored by git, as for `mote bench`'s and
`mote test --host`'s last runs). `MOTE_CACHE=DIR` puts it in `DIR` for any
program, a single file included; `MOTE_CACHE=off` (or `0`) and `--no-cache`
turn it off; `mote lsp`'s checks never use it. A directory that cannot be
made turns it off for that run (`--cache` says why).

On by default, because a hit can only give what the analysis would have
given (§3.4: the key is the analysis's whole input, and a pass that reports
anything is run again without the cache), and the suite runs every golden
case with it on (below). What it buys is speed: on the synthetic project
(§7) a warm `mote check` is about a third faster than one without the
cache, the root pass analysing nothing.

`test/run.sh` exports `MOTE_CACHE` as a temporary directory it removes at
the end: the suite writes no `.mote/cache` into the tree, and every golden
case, `mote test std` and the scripts it runs go through the cache, warm
where programs share modules (std's above all). `test/cache/run.sh` runs a
sample cold, warm and without the cache and compares the images byte for
byte (§9).

## 2. The store

An entry is `<dir>/<xx>/<key>.mcache`, `<key>` the 64 hex digits of a
SHA-256 and `<xx>` its first two, so that no directory holds more than a
few hundred files. The key is SHA-256 over:

1. the magic `MCAC` and `CACHE_VERSION` (2), which changes with the
   entry format or the root pass's coding;
2. the compiler's **tag**: SHA-256 of `CACHE_VERSION`, `cache.c`'s build
   time (`__DATE__ __TIME__`) and, when `argv0` or `PATH` finds the running
   executable, its size, inode and modification time (nanoseconds
   included), so that a rebuilt `mote` never reads another build's entries;
3. the entry's kind (`CACHE_KIND_ROOTS`, 1) and the pass's key material
   with its length.

The file is an 88-byte header and the payload, integers little-endian:

| offset | size | field |
| --- | ---: | --- |
| 0 | 4 | magic `MCAC` |
| 4 | 4 | version |
| 8 | 4 | kind |
| 12 | 4 | flags, 0 |
| 16 | 32 | the key, as the file is named |
| 48 | 8 | the payload's length |
| 56 | 32 | SHA-256 of bytes 0..55 and the payload |
| 88 | n | the payload |

Limits: `CACHE_MAX_ENTRY` (16 MiB) per entry, `CACHE_PATH_MAX` (4096)
per path, `CACHE_STR_MAX` (64 KiB) per string in a payload; an entry over
the first is not written and the module says so in the report.

The byte coding of keys and payloads (`cache_put_*`, `cache_get_*`):
unsigned LEB128, zigzag LEB128 for signed values, a string as LEB128 of
its length plus one (0: none) and its bytes. A reader that runs past the
end, meets a varint longer than 64 bits or a string longer than what is
left sets `bad` and returns zeros, so a decoder checks once at the end.

## 3. The root pass's cache

### 3.1 Units

A **unit** is a module, or the modules of a cycle of calls between modules:
the strongly connected components of the graph whose nodes are modules and
whose edges are the root CFGs' calls (`O_CALL`; for a call through a
function value, `O_CALLV`, every function the program uses as one). They are
found by Tarjan's algorithm (iterative), which emits a unit after every
unit it calls. The members of a unit are sorted by name, so that its key
does not depend on the load order.

In that order each unit's summaries come from the cache or are computed:
the analysis of its functions, in the program's callee-first order, round
after round until none changes (as roots_check's loop, docs/roots.md §6,
restricted to the unit). Every unit it calls is final by then, and
summaries depend only on callees, so this is the program's fixpoint.

### 3.2 The key

What `analyse()` reads of a function is its root CFG (lowered from the
checked AST: the source as the types of everything it names made it), the
summaries and parameters of its callees, and, through a static's entry,
whether the static's type can shrink. A unit's key material is therefore:

- `"roots"`, the number of member modules; per member its name, its
  number of functions, and per function in collect order: its name, its
  parameters' names, async or not, whether it is async `main`, and its CFG
  if it has one: the parameter entries, every entry (kind, depth,
  parameter, a static by module, name and shrinkability, else the decl's
  name and kind, and the hidden name), every temporary's block, op and
  state slot, and every block's successors and ops (kind, flag, operands,
  arguments, the callee by module and place in its module, the method or
  callee name, the span by file name and offsets, the constant root set);
- the **interfaces** of the functions of other units it calls, sorted by
  module name and place: SHA-256 of the function's identity, parameters'
  names, async flag, which parameters hold references, and its summary
  with each list's entries sorted and without their spans.

A deviation from the plan, which keys a module on its source text, its
imports' interfaces, the manifest and the lockfile: those are what the CFG
is made from, and keying on the CFG is exact where keying on text would
need a definition of "interface" that misses nothing (a type function's
body in an imported module, a constant a type depends on, the pointer
size of the target). The cost is that the front end runs up to the root
pass on every module, cached or not (§7 measures what that leaves). Spans
are in the key: an edit that moves the text of a module recomputes it, and
only it, unless its interface changed. Interfaces leave spans out, which
only messages show (§3.4), so an edit in one module does not recompute the
modules that call it.

A unit is **not cached** (computed every time, and the report says why)
when one of its CFGs calls through a function value (the candidates are
the program's, not the unit's), names a static that its module's items do
not (a static an entry could not find again; so is a unit that calls a
function whose summary names one), or hit a limit; and no unit of a
program in which two modules have one name is.

### 3.3 The payload

Per member module in key order, per function: its summary (returns, then
stores, truncations and aliases with their spans), the static truncations
and escapes its report round recorded (the static, the span, where the
reference went), and the specialisations its calls made, in order (the
callee, the pattern key, the call's span). Module and file names are
written in full where first used in an entry and by number after that
(at most `ROOTS_MAX_DEC_TABLE`, 4096, each; at most `ROOTS_MAX_DEC_INST`,
65536, specialisations per function). Decoding finds modules by interned
name, statics in their module's items (with the same shrinkability),
callees by place and files by name, and checks every count against its
limit; a payload that names a module, static or function this program
does not have counts as poisoned (§4). A span whose file this program
does not have, or that does not fit its file, is decoded as no span: a
unit's key leaves out the spans its callees' summaries carry, so two
programs that name their files otherwise (a std found by another path)
share an entry, and spans only show in messages, which never come from
the cache (§3.4). Summaries are
applied only when the whole payload decoded.

### 3.4 Messages and the run without the cache

With the cache the root pass runs with its messages **held**
(`diag_hold`): counted, not printed. The report round analyses each
computed function as before and replays a cached one: its events go to the
program's lists for the static check (T4), its specialisations to their
callees' instance lists. If the pass reported nothing (and no replayed
specialisation went over `ROOTS_MAX_INSTANCES`), that is the result, and
every computed unit is stored. Otherwise the counts are forgotten
(`diag_unhold(…, 1)`) and the pass runs again without the cache, printing
as it always has: every message the root pass ever prints comes from the
analysis itself, in its own order. An error-free root pass has no effect on
what follows but `--check-roots`'s sites, and with `--check-roots` the
cache is not used; nor for `--roots` (a dump), `--no-root-check` and mote
lsp's hover.

## 4. Poisoning

`cache_lookup()` reads an entry only if it is a regular file between 88
bytes and `CACHE_MAX_ENTRY`, its magic, version, kind and flags are the
expected ones, its length is the header's, the key in it is the key it is
named by, and the SHA-256 of header and payload is the one it carries.
Anything else is **poisoned**: the unit is computed, written again, the
report says `poisoned` with the reason, and a warning on standard error
names the module and the reason (not through `diag`, so it changes no
count). A payload that passes the check and names what the program does
not have is treated the same way. `test/unit/test_cache.c` covers each
check; `test/cache/run.sh` edits an entry by hand.

## 5. Atomic writes

`cache_store()` writes the header and payload to
`<xx>/.tmp.<key16>.<pid>.<seq>` (created with `O_EXCL`), closes it and
renames it over the entry; on any failure the temporary file is removed. A
reader sees the old entry, the new one or none; two builds writing the same
key write the same bytes.

## 6. The report

`--cache` (on any command that runs the front end) prints, after the front
end, a line per module in load order and the counts:

```
module m4: hit
module m5: computed
module std.fmt: not cached (a call through a function value, or a static no entry can name)
module m6: poisoned (.mote/cache/0a/0a4c….mcache: its SHA-256 does not match its contents)
cache: 186 hit, 1 computed, 1 poisoned, 1 not cached
```

or `cache: off (why)`, or `cache: the root pass did not use it` (a dump,
`--check-roots`, or the front end stopped before the root pass). When the
pass ran again without the cache, every module says so. At most
`CACHE_REPORT_MAX` (4096) lines; the rest are counted.

## 7. The build-time gates

`bench/cache/gen.sh DIR [NMODS] [NFNS]` writes the synthetic project: a
host program (linux-aarch64), 190 modules of 23 functions, about 100 000
lines; module K uses modules K−1 and K−7, `main` calls every function of
the last eight, which reach all the others. `bench/cache/run.sh MOTE`
generates it in a temporary directory and measures, as medians:

- a **clean build** (`mote build`, no `.mote/cache`), ≤ 8 s;
- a **one-file edit** rebuilt (a line inserted at the top of a module in
  the middle of the chain, the cache warm), ≤ 2 s;
- **mote check** of the same project, warm, ≤ 300 ms; and, for the record,
  the build without the cache and the cold and uncached check.

`UPDATE=1` rewrites the machine's section of `bench/cache/results.md`; the
numbers committed there are the Mac's (Apple M5) and the x86-64 timing
box's (an i9-13900HX container). The plan says "on the CI machine": a
shared GitHub runner's timings are noisy, so CI's `build-gates` job runs
the script by hand (workflow dispatch), as `speed-x86` does, outside
`ci-finished`. On the Mac every gate is met by the script's run. On the
x86-64 box the script's run (of the code before the root pass's
allocation changes of §8) met the two build gates and missed the check
gate by 11 ms (311 ms); after those changes a warm `mote check` there took
261 ms (median of five, by hand), and the script could not be run again
(the SSH agent was locked). Running it there is the open step.

What the cache does not hold, though the plan names it: the checked AST
and the IR. Lowering is on demand from reachability and the IR points into
the checked AST (types, declarations, nodes, constant values), which every
later pass reads, so caching either means serialising the checked AST of
every module: a far larger change than this task, with the gates already
met without it (the whole build of the synthetic project is under a
second). That is the work if a larger program needs it: an AST and type
table coding, per-module type checking against imported interfaces, and
lowering from the cached form.

## 8. The speed work

Measured on the synthetic project, the gates were missed before the cache
by things that grew with the program faster than linearly; each is fixed
where it was:

- `src/inline.c`, `find_recursion`: a breadth-first walk from every
  function (quadratic in a deep call chain, half the build) became Tarjan's
  algorithm over the call graph.
- `src/opt.c`, `mconst_run`: the interprocedural constants swept every
  function until nothing moved (a sweep per level of a deep chain) and now
  keep a worklist: a function is analysed again when its parameters, its
  executed flag or a callee's result moved. The fixpoint is the same.
- `src/module.c`, `find_module_named`: a module found once is found again
  by name (`struct program`'s memo), not by realpath, which read the
  working directory on every `use`.
- `src/lex.c`: a keyword or operator is compared on its length and first
  byte before its bytes.
- `src/driver.c`, `front_end`: `[target] host` or `device` of mote.toml is
  read before the first load (`program_find_proj`), so a project for a
  host or another family is loaded once, not loaded and then loaded again.
- `src/roots.c`: every function started with its own summary (fixed lists,
  10 KB) and its own table of `ROOTS_MAX` entries (4 KB), zeroed, about
  130 MB for the project; now functions share one empty summary until
  something is added to theirs, and the entries grow by doubling up to
  `ROOTS_MAX`. The limits are the same.
- `src/ir.h`: `IR_MAX_FUNCS` 4096 → 32768 (the project has about 9 000
  functions).

Left as found: `stacks_check` (`src/stacks.c`) zeroes large fixed
per-function records too, about a sixth of a warm `mote check` of the
project, and the AST of 100 000 lines takes most of the 290 MB a check
holds; neither is this task's.

## 9. Tests

- `test/unit/test_cache.c` (in `test/run.sh`): the coding and its
  refusals, keys and what they depend on, lookup, store, the atomic write,
  every poisoning of §4 and the recovery, the report.
- `test/cache/run.sh MOTE ROOT`: a sample of the suite's programs (golden
  cases of several parts and hosts, projects, and the synthetic project
  small) built cold, warm and with `--no-cache`, every image byte for byte;
  the poisoning test (an entry edited by hand: the warning, the report, the
  same image, and a hit after); the stale-key test (a body edit recomputes
  that module alone; an edit that changes a function's summary recomputes
  it and its callers, nothing else; a root error in a cached program prints
  what the uncached one does); and nothing written into the tree.
