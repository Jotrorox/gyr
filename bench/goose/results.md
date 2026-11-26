**More than 20 % behind (geometric mean 2.14 × Goose's time): optimiser work in task 79 comes before everything in M16.**

# Goose's benchmarks on Mote's own AArch64 backend (Phase 4 task 71)

Goose's sixteen benchmarks, ported to Mote (`bench/goose/NAME.mt`, one
file each, docs/host.md §15), against Goose itself, both built and run
natively on the same Mac on the same day, 2026-11-25.

| | |
|---|---|
| machine | MacBook Air, Mac17,3, Apple M5 (10 cores: 4 Super, 6 Efficiency), 16 GB, fanless |
| OS | macOS 27.3 (26C5035r) |
| C compiler | Apple clang 21.0.0 (clang-2100.4.1.1) |
| Goose | github.com/aardappel/goose at 1838de45 (`goose 1838de4`, runtime 68cc5acec0ef), its compiler built from that source with the clang above (`cmake -DCMAKE_BUILD_TYPE=Release`, Ninja); each benchmark `goose -O2 --standalone` to C, then `clang -O2 -DGS_STACK_RESERVE=2147483648ull -pthread -lm`, as Goose's `bench/run_bench.py` builds its clang rows |
| Mote | this tree's `mote build --host macos-aarch64`, `bench/goose/mote.toml` (`opt = "speed"`, `[memory] data = "1024 MB"`): a Mach-O signed ad hoc, no C compiler anywhere |
| size | Goose's large size of each benchmark (`bench/goose/sizes.txt`) |
| timing | whole process, as Goose measures its results: two warm-up runs, then the best of three (`bench/goose/wall.c`); input generation, construction and teardown inside |
| checked | every port prints Goose's lines byte for byte at the small, medium and large sizes (`bench/goose/expected/` has Goose's small and large lines; `sh bench/goose/run.sh ./mote .`, in ./test/run.sh, checks the small size every run) |
| command | `GOOSE=…/build/goose GOOSE_BENCH=…/goose/bench/goose sh bench/goose/run.sh ./mote . compare` |

## The result

Ratio = Mote's time / Goose's time: above 1.00 Mote is slower. The run
below is the last one, 01:47 to 01:50, with the optimiser work of this task
in (below).

| benchmark | Goose file | Mote ms | Goose ms | ratio |
|---|---|---:|---:|---:|
| sum | sum.goose | 874.4 | 418.4 | 2.09 |
| push | push.goose | 240.3 | 178.7 | 1.34 |
| strlist | strlist.goose | 619.1 | 365.3 | 1.69 |
| records | records_var.goose | 864.7 | 675.9 | 1.28 |
| tree | tree.goose | 1326.3 | 550.0 | 2.41 |
| interp | interp.goose | 114.4 | 56.8 | 2.02 |
| graph | graph_csr.goose | 823.7 | 545.7 | 1.51 |
| words | words.goose | 2487.5 | 784.1 | 3.17 |
| particles | particles_scalar.goose | 1872.6 | 1024.3 | 1.83 |
| sexp | sexp.goose | 2611.4 | 2765.7 | 0.94 |
| lru | lru.goose | 2626.4 | 1227.6 | 2.14 |
| scene | scene.goose | 1920.7 | 358.8 | 5.35 |
| calc | calc.goose | 835.1 | 578.1 | 1.44 |
| bintrees | bintrees.goose | 564.2 | 320.4 | 1.76 |
| respond | respond_stream.goose | 1437.2 | 596.6 | 2.41 |
| blur | blur.goose | 5208.4 | 447.7 | 11.63 |
| **geometric mean** | | | | **2.14** |

**The machine was not quiet**, and the numbers should be read as such: the
load average stood at 6 to 10 through every run (an IDE, a browser, the
window server, and a leftover busy-loop process from earlier work spinning
one core that could not be stopped from here). Single rows moved by up to
±40 % between runs, on both sides (Goose's sexp took 1728 ms in the first
run and 2766 ms in this one; its calc 719 and 1087 ms). The geometric mean
moved far less, and every run of it is far over the 20 % line:

| run | when | Mote | load average | geometric mean |
|---|---|---|---|---:|
| 1 | 00:25 | before this task's optimiser work, three port agents still finishing | 6–9 | 2.62 |
| 2 | 00:42 | after it | 9–11 | 2.23 |
| 3 | 01:47 | after it (the table above) | 6 | 2.14 |

No row is blocked: all sixteen run and agree with Goose.

## The threaded Mandelbrot (task 76)

Goose's `samples/23_mandelbrot_threads.goose` (78 × 36 cells, 20 000
iterations at most) ported as `bench/goose/mandel.mt` (docs/threads.md
§10): main renders the rows serially, then queues a job per row through
`thread.qput`, spawns `thread.workers()` `#[thread]` workers (as many as
the CPUs: Goose's `hardware_threads()`), takes the rows back through
`thread.qget<Row>()` in whatever order they come, prints them in order and
checks them against the serial render. Its lines are Goose's byte for
byte at the small size (2 000 iterations, checked by `bench/goose/run.sh`
and `test/threads/run.sh` every run, on both AArch64 hosts, plain and
with `--check-roots`) and at the large one. Timed on 2026-11-26, 12:39,
on the machine above (load average about 3), Goose built from 1838de45
with the same clang, as the sixteen were, whole processes, two warm-ups
then the best of five, three runs (`GOOSE=… GOOSE_BENCH=… ONLY=mandel
REPS=5 sh bench/goose/run.sh ./mote . compare`):

| benchmark | Goose file | Mote ms | Goose ms | ratio | threads |
|---|---|---:|---:|---:|---:|
| mandel | samples/23_mandelbrot_threads.goose | 33.7 | 27.9 | 1.21 | 10 |

(The best of the three runs; the others 1.23 and 1.26.) Each program
prints its two phases on stderr; the runs said, for Mote, `serial 27-28
ms, 10 threads 4 ms`, and for Goose, `serial 22.3-26.7 ms, 10 threads
3.5-5.5 ms`: the gap is the serial
render's scalar `f64` loop (task 79's, as in the sixteen), while the
threaded phase, the spawns, the queues and the joins of ten workers, is
within a third of a millisecond of Goose's. In the linux-aarch64
container (podman machine, 5 CPUs, kernel 7.2) the same image runs five
workers, `serial 28 ms, 5 threads 6 ms` over three runs, its lines
Goose's large ones; Goose's C is not built there (the container has no C
compiler). The row stays out of the sixteen's geometric mean, which the
plan defines over Goose's run_bench.py set.

## The decision for task 79

Mote trails by 2.1×, not by 20 %. The concept's claim that Mote's speed
comes from layout rather than from the optimiser does not hold on this
backend yet: where the layouts are the same (sum, push, graph, particles,
lru) Mote is 1.3 to 2.2 × slower, and the one row where layout should win
outright (records, a variable-mode enum log) is 1.3 × slower, not faster.
So, as the plan says, the optimiser work of task 79 comes before
everything in M16. What the listings and these numbers point at, in order
of what it would buy:

1. **Vectorisation.** blur (11.6 ×) is clang turning the 3×3 stencil into
   NEON; Mote's scalar loop is about 170 instructions a pixel. Even a
   perfect scalar loop would stay several times behind. std.simd's NEON
   lowering (task 79's plan) or an auto-vectoriser for such loops is the
   only thing that closes it.
2. **Bounds checks over `usize`.** The range analysis tracks integers of at
   most 32 bits, so on a host every index (a `usize`) keeps its check, with
   a reload of the length: blur's nine loads, scene's 9 bounds and 6
   overflow checks in `compose`, particles, graph. 64-bit ranges, and facts
   about a growing array's length, remove most of them (Goose proves them
   with `checkfree` and typed indices).
3. **Addressing and allocation.** No folding of an offset into a load or a
   store (`add; add; ldr` where `ldr [x, #off]` would do), constants
   rebuilt inside loops, heavy spills in large functions (words' probe
   loop), byte-at-a-time copies in std.str's `push_bytes` (respond).
4. **Inlining and calls.** Small helpers stay calls under `opt = "speed"`
   (words' `hash_le32`/`hash_le64`, 3.2 ×), recursion is never unrolled
   (tree, bintrees).
5. **A push** reloads the data stack's region base from memory, compares
   the top with the limit and stores the top and the length every time:
   about 15 instructions where Goose's C is 3 (strlist, sum's build).
6. **Division by a constant** is `udiv` + `msub` (every benchmark's
   generator, interp's `% M` four times a node), not a multiply by the
   reciprocal.

## What this task changed in the optimiser, and what it bought

Measured on blur alone (the same machine, minutes apart): 9.71 s before,
7.94 s with (a), 5.2–7.4 s with all four.

- **(a) An outer loop's counter keeps its range in an inner loop**
  (`src/opt.c`, docs/passes.md §5, `test/opt/checks_nested.mt`). The range
  analysis widened every register at a loop head, so an outer counter
  became its type's whole range in an inner loop and every overflow check
  of `y * W + x` stayed. A head now widens only what its back edges bring
  beyond the join of its forward edges. It is target-independent: it also
  removed checks in the RP2040/RP2350 HAL (`core_launch`'s `i += 1`), so
  images, cycle counts and the committed WS2812 logs moved (re-recorded:
  `test/security/identical.txt`'s note, `test/hw/*/ws2812.vcd.txt`,
  `test/hw/rp2350/ws2812.sim.log`, the sizes).
- **(b) An overflow check branches on the flags** (`src/a64_sel.c`):
  `adds; b.vc` instead of `adds; cset; cbz`.
- **(c) A multiply by a power of two is a shift**, and so are an unsigned
  division and remainder (`src/a64_sel.c`).
- **(d) An element's address goes straight into its register**
  (`src/a64_sel.c`), not through a scratch register and a `mov`.

(b)–(d) are small; together with (a) they moved the geometric mean from
2.62 to about 2.2, part of which is the first run's heavier load.

## Representation differences (the algorithms are Goose's)

Each port's header names its own. The ones forced by gaps in Mote today:

- **Growing arrays cannot be statics**: Goose's global pools and buffers
  are locals of main passed by reference (every port that has one).
- **Relative links are at most `&<u16>`** (Goose uses `&<u32>`): tree,
  interp, bintrees, scene, lru and calc link by `u32` (calc `u16`)
  indices; sexp keeps `?&<u16>` links (a link stays within one form).
- **A variable-mode payload holds neither links, varints nor
  variable-length bytes, and a sequential array is iterated, not indexed**:
  interp, calc and sexp use fixed-mode nodes (larger than Goose's);
  records keeps its variable-mode log but stores `Say`'s text as a capped
  `[u8; ..15]` (21 bytes where Goose uses 6 plus the letters).
- **`[[u8]; >..]` is not supported**: strlist writes Goose's inline-string
  block out by hand (one byte of length, then the bytes).
- **`Pool(T, N)` holds at most 65 535 slots**: lru's slot pool is a growing
  array and a freelist, written out.
- **No `checkfree`** over `usize` indices: blur, scene and graph keep
  their checks where Goose proves them away.
- Smaller: a push gives no reference (the index is taken before it);
  `for p in &mut xs` cannot write through a struct element (index loops);
  an `f32` constant cannot be `const`, and `0.0 - x` needs a typed zero.

## Deferred

- **The threaded matmul** of Goose's `bench/kostya` suite. The threaded
  Mandelbrot, the one task 76's Done line names, is above. Goose's matmul
  hands each worker the whole matrix as a spawn argument (`thread_fn
  worker(a_cells: f64[], n: i64)`); a Mote thread fn takes no parameters
  (docs/threads.md §1) and a queue carries fixed-size flat values, so the
  port would send the matrix row by row through a queue to every worker:
  a different algorithm's costs, not ported.
- The x86-64 repeat on a CI runner against Goose's Linux build is M17's.

## Bugs found by the ports, fixed in this task

- `[[u8]; >..]` type-checked, built and read garbage: refused now
  (`test/stacks/err_unsized.mt`).
- A `?&T` value in a struct literal's relative-link field was stored as an
  address (a bus error or a wrong value): refused now, as docs/bytes.md §5
  says (`test/types/err_link_literal.mt`).
- A growing array's length on a host was a `u16`, so a push past 65 535
  elements trapped: it is a `u32` now, and `[memory] data` takes up to
  1024 MB on a host (docs/host.md §13.1, `test/host/bigarray.mt`,
  `test/stacks/bigdata/`).
- A syntax error in a project whose mote.toml names a host was reported
  twice (test/host/run.sh checks it once).
