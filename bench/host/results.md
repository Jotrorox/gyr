# The host speed gates (Phase 4 task 87)

The concept's host table, every row Mote against what that machine's own
compiler makes of the same algorithm, both built and run natively on the
same machine at the same time (docs/host.md §20 is the spec; the speed
passes this task added are §17's steps 0 and 5 and docs/passes.md §5):

- **kernels** against portable C at `clang -O2`, gate ≤ 1.20: CRC32,
  ChaCha20 and SHA-256 (std's code, `bench/kernels/`) and a JSON
  tokeniser (`speed/json.mt`, `speed/c/json.c`);
- **simd** against hand-written intrinsics C (NEON on AArch64, AVX2 on
  x86-64), gate ≤ 1.10: the SIMD line counter (`bench/simd/`), a 32-tap
  FIR filter and a 3×3 convolution in std.simd (`speed/fir.mt`,
  `speed/conv2d.mt`, `speed/c/`);
- **goose**: Goose's sixteen benchmarks and the threaded Mandelbrot
  (`bench/goose/`) against Goose's own build, ≤ 1.20 (task 71's line);
- **cpp**: the same ports against Goose's idiomatic C++ (`goose_cpp.txt`)
  and an order book (`speed/orderbook.mt`) against idiomatic C++ of our
  own (`speed/cpp/orderbook.cpp`), `clang++ -std=c++20 -O2`: no gate; the
  plan expects Mote to be faster where the C++ allocates per object
  (`alloc`), by the mechanism Goose reports (objects in growing arrays on
  a data stack, freed by moving its top, against a `new` and a `delete`
  each), and the result is written down either way.

Command: `GOOSE=…/build/goose GOOSE_BENCH=…/bench/goose UPDATE=1 sh
bench/host/run.sh ./mote . compare` writes this machine's section below.
Every row is 20 runs a side after two warm-ups, the sides taking turns run
by run; the number is the median; a side whose spread, (max − min) /
median, is over 5 % (mote bench's tolerance rule, docs/tools.md §2.9)
makes the row NOISY, which is no result. A kernel is timed by its own
clock around the kernel; every other row as a whole process. A ratio is
Mote / the other: above 1 Mote is slower.

<!-- run.sh: macos-aarch64 from here to its end mark, written by UPDATE=1 sh bench/host/run.sh MOTE ROOT compare -->
| | |
|---|---|
| when | 2026-11-27 03:53 to 04:17 |
| machine | Mac17,3, Apple M5, 10 CPUs, macOS 27.3 |
| Mote | mote 0.0.0 (0236d330e91a-dirty), `mote build --host macos-aarch64` (`opt = "speed"`) |
| C | Apple clang version 21.0.0 (clang-2100.4.1.1): `-std=c11 -O2` |
| C++ | Apple clang version 21.0.0 (clang-2100.4.1.1): `-std=c++20 -O2` |
| Goose | goose v2026.4-86-g1838de45 (runtime 68cc5acec0ef), its C built by the C compiler above with `-O2` |
| timing | 20 runs a side after two warm-ups, the sides taking turns; the median; a spread over 5 % is NOISY (mote bench's rule); load average 2.06 2.75 3.10 before, 3.26 3.04 3.04 after |

Kernels against portable C (gate ≤ 1.20; the kernel's own clock):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| crc32 | 64 MB x 16 | 1903.8 | 1909.5 | 1.00 | 1.00 | **PASS** (≤ 1.20) | 0.9 % / 0.2 % | C, clang -O2 |
| chacha20 | 64 MB x 4 | 601.4 | 252.6 | 2.38 | 2.29 | NOISY (MISS by medians and by minima) | 15.5 % / 0.5 % | C, clang -O2 |
| sha256 | 64 MB x 2 | 404.2 | 330.9 | 1.22 | 1.23 | **MISS** (≤ 1.20) | 1.1 % / 1.6 % | C, clang -O2 |
| json | 32 MB x 16 | 727.2 | 397.3 | 1.83 | 1.74 | NOISY (MISS by medians and by minima) | 9.2 % / 1.8 % | C, clang -O2 |

std.simd against hand-written intrinsics C (gate ≤ 1.10; fir and conv2d by their own clock, the line counter as a process reading its file):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| lines | 1073741824 bytes | 61.6 | 59.1 | 1.04 | 1.05 | NOISY (PASS by medians and by minima) | 1.8 % / 6.4 % | C, NEON/AVX2 intrinsics |
| fir | 4194304 x 48 | 279.2 | 222.9 | 1.25 | 1.20 | NOISY (MISS by medians and by minima) | 29.2 % / 3.9 % | C, NEON/AVX2 intrinsics |
| conv2d | 2048x2048 x 400 | 704.1 | 512.1 | 1.38 | 1.39 | NOISY (MISS by medians and by minima) | 14.8 % / 6.9 % | C, NEON/AVX2 intrinsics |

Goose's benchmarks against Goose (≤ 1.20, task 71's line; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 730.5 | 293.2 | 2.49 | 2.47 | NOISY (MISS by medians and by minima) | 11.1 % / 4.1 % | Goose sum.goose |
| push | N = 64000000 | 189.5 | 150.1 | 1.26 | 1.25 | NOISY (MISS by medians and by minima) | 7.6 % / 4.9 % | Goose push.goose |
| strlist | N = 8000000 | 456.0 | 295.1 | 1.55 | 1.54 | NOISY (MISS by medians and by minima) | 19.0 % / 6.3 % | Goose strlist.goose |
| records | N = 16000000 | 551.6 | 343.3 | 1.61 | 1.59 | **MISS** (≤ 1.20) | 4.6 % / 2.1 % | Goose records_var.goose |
| tree | N = 24 | 569.3 | 411.6 | 1.38 | 1.38 | NOISY (MISS by medians and by minima) | 16.6 % / 6.1 % | Goose tree.goose |
| interp | N = 24 | 98.8 | 49.5 | 2.00 | 1.98 | NOISY (MISS by medians and by minima) | 8.1 % / 8.4 % | Goose interp.goose |
| graph | N = 2000000 | 653.6 | 462.9 | 1.41 | 1.42 | NOISY (MISS by medians and by minima) | 7.7 % / 4.5 % | Goose graph_csr.goose |
| words | N = 16000000 | 1993.0 | 654.0 | 3.05 | 3.02 | **MISS** (≤ 1.20) | 3.8 % / 1.7 % | Goose words.goose |
| particles | N = 4000000 | 1206.9 | 688.1 | 1.75 | 1.71 | **MISS** (≤ 1.20) | 4.1 % / 0.8 % | Goose particles_scalar.goose |
| sexp | N = 300000 | 2096.4 | 1080.1 | 1.94 | 1.95 | **MISS** (≤ 1.20) | 2.5 % / 3.8 % | Goose sexp.goose |
| lru | N = 32000000 | 1966.2 | 1073.7 | 1.83 | 1.84 | NOISY (MISS by medians and by minima) | 2.4 % / 7.3 % | Goose lru.goose |
| scene | N = 16 | 731.4 | 287.4 | 2.54 | 2.56 | **MISS** (≤ 1.20) | 3.7 % / 2.9 % | Goose scene.goose |
| calc | N = 1600000 | 672.4 | 469.1 | 1.43 | 1.42 | NOISY (MISS by medians and by minima) | 10.6 % / 8.4 % | Goose calc.goose |
| bintrees | N = 19 | 463.8 | 197.3 | 2.35 | 2.25 | NOISY (MISS by medians and by minima) | 13.1 % / 20.2 % | Goose bintrees.goose |
| respond | N = 1600000 | 961.9 | 399.6 | 2.41 | 2.41 | **MISS** (≤ 1.20) | 2.8 % / 0.9 % | Goose respond_stream.goose |
| blur | N = 8192 | 4211.2 | 223.0 | 18.88 | 18.81 | **MISS** (≤ 1.20) | 3.5 % / 1.2 % | Goose blur.goose |
| mandel | N = 20000, threads | 35.7 | 29.7 | 1.20 | 1.21 | **MISS** (≤ 1.20) | 2.5 % / 4.6 % | Goose 23_mandelbrot_threads.goose |

Against idiomatic C++ (no gate: faster or slower, written down; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 730.5 | 341.4 | 2.14 | 2.13 | NOISY (slower by medians and by minima) (flat: information) | 11.1 % / 10.2 % | C++ vector (flat) |
| push | N = 64000000 | 189.5 | 206.7 | 0.92 | 0.91 | NOISY (faster by medians and by minima) (flat: information) | 7.6 % / 26.4 % | C++ vector, indices (flat) |
| strlist | N = 8000000 | 456.0 | 333.1 | 1.37 | 1.37 | NOISY (slower by medians and by minima) | 19.0 % / 4.1 % | C++ vector<string> (alloc) |
| records | N = 16000000 | 551.6 | 743.8 | 0.74 | 0.74 | faster | 4.6 % / 2.0 % | C++ virtual + unique_ptr (alloc) |
| tree | N = 24 | 569.3 | 871.5 | 0.65 | 0.66 | NOISY (faster by medians and by minima) | 16.6 % / 6.8 % | C++ unique_ptr (alloc) |
| interp | N = 24 | 98.8 | 79.1 | 1.25 | 1.25 | NOISY (slower by medians and by minima) | 8.1 % / 13.8 % | C++ virtual + unique_ptr (alloc) |
| graph | N = 2000000 | 653.6 | 1335.8 | 0.49 | 0.48 | NOISY (faster by medians and by minima) | 7.7 % / 2.0 % | C++ vector<vector> (alloc) |
| words | N = 16000000 | 1993.0 | 1842.0 | 1.08 | 1.11 | NOISY (slower by medians and by minima) | 3.8 % / 7.2 % | C++ unordered_map<string> (alloc) |
| particles | N = 4000000 | 1206.9 | 755.6 | 1.60 | 1.58 | slower (flat: information) | 4.1 % / 4.1 % | C++ AoS, elementwise (flat) |
| sexp | N = 300000 | 2096.4 | 1675.8 | 1.25 | 1.26 | NOISY (slower by medians and by minima) | 2.5 % / 11.4 % | C++ unique_ptr + string (alloc) |
| lru | N = 32000000 | 1966.2 | 5389.3 | 0.36 | 0.36 | faster | 2.4 % / 1.3 % | C++ list + unordered_map (alloc) |
| scene | N = 16 | 731.4 | 424.8 | 1.72 | 1.71 | NOISY (slower by medians and by minima) | 3.7 % / 20.9 % | C++ unique_ptr children (alloc) |
| calc | N = 1600000 | 672.4 | 11484.2 | 0.06 | 0.06 | NOISY (faster by medians and by minima) | 10.6 % / 1.7 % | C++ unique_ptr + exceptions (alloc) |
| bintrees | N = 19 | 463.8 | 1531.3 | 0.30 | 0.29 | NOISY (faster by medians and by minima) | 13.1 % / 4.8 % | C++ new/delete (alloc) |
| respond | N = 1600000 | 961.9 | 840.8 | 1.14 | 1.16 | slower | 2.8 % / 2.3 % | C++ DTO + string (alloc) |
| blur | N = 8192 | 4211.2 | 1573.1 | 2.68 | 2.66 | slower (flat: information) | 3.5 % / 0.2 % | C++ flat indexing (flat) |
| orderbook | N = 20000000 | 577.4 | 1053.8 | 0.55 | 0.55 | faster | 2.2 % / 0.9 % | C++ map + list + unordered_map (alloc) |

<!-- run.sh: macos-aarch64 end -->

<!-- run.sh: linux-x86_64 from here to its end mark, written by UPDATE=1 sh bench/host/run.sh MOTE ROOT compare -->
**Pending: the x86-64 machine was unreachable** when this task ran (its
SSH key sits in a 1Password agent that was locked, and nobody was awake
to unlock it); there is no GitHub remote for a hosted runner either. Every
row of the table above is to be measured there by `GOOSE=/root/goose/build/goose
GOOSE_BENCH=/root/goose/bench/goose UPDATE=1 sh bench/host/run.sh ./mote .
compare` (clang 19 there; the intrinsics built with `-mavx2`), which
replaces this paragraph. What is known of x86-64 already, from task 69 on
that machine (bench/goose/results.md, bench/simd/results.md): Goose's
sixteen at a geometric mean of 1.85 × Goose's time, the threaded
Mandelbrot 1.23 to 1.38, the line counter 1.11 to 1.13 × the AVX2 C —
all before this task's optimiser work. The programs of this suite were
checked on x86-64 under QEMU (their lines, no times).
<!-- run.sh: linux-x86_64 end -->

## The result on the Mac (Apple M5, 2026-11-27)

| gate | rows | pass | miss |
|---|---|---|---|
| kernels ≤ 1.20 × clang -O2 | 4 | crc32 (1.00) | sha256 (1.22), json (1.83), chacha20 (2.38) |
| simd ≤ 1.10 × intrinsics C | 3 | the line counter (1.04) | fir (1.25), conv2d (1.38) |
| Goose ≤ 1.20 | 17 | none (the threaded Mandelbrot 1.20, just over) | the sixteen, geometric mean **2.16** (from 1.26 to blur's 18.9) |
| idiomatic C++, `alloc` rows | 13 | faster in 7: calc 0.06, bintrees 0.30, lru 0.36, graph 0.49, orderbook 0.55, tree 0.65, records 0.74 | slower in 6: words 1.08, respond 1.14, sexp 1.25, interp 1.25, strlist 1.37, scene 1.72; geometric mean of the 13: **0.65** |

**Two gates of the plan pass on the Mac (crc32, the line counter); the
others miss, and each miss is a Phase 5 task below.** Against idiomatic
C++ the expectation holds where allocation is the cost (a node, a list
entry or a hash entry per object: Mote 1.4 to 17 × faster) and fails
where the code generation gap outweighs it (the same programs are 1.4 to
2.5 × behind Goose, whose layout is Mote's).

**Noise.** The Mac was not idle: a podman machine's guest had kept one
core at 100 % for eight hours (a container another session started, left
running), IDEs were open, and the load average stood at 2 to 3 through
every run. The C and Goose sides mostly stayed within mote bench's 5 %;
the rows marked NOISY are mostly Mote's own spread. Mote's FIR filter
times its 48 passes in two states, about 4.7 and 6.3 ms a pass, switching
every few seconds within one run (C's passes: 4.1 to 4.4 ms; the same
when C's arrays are laid out as Mote's, 148 bytes before a page's end, so
it is not the data's placement), and ChaCha20 does the like: a NOISY
verdict there is a property of Mote's code on this core, not of the
runner. Every NOISY row's medians and minima fall on the same side of the
gate, so no verdict above depends on which run is believed.

## What this task changed, and what it bought

The same table with the compiler as this task found it (`compare_base`,
the same sources, the same hour; Mote's medians):

| row | before | after | ratio before → after |
|---|---:|---:|---|
| conv2d | 1359.1 ms | 704.1 ms | 2.56 → 1.38 |
| fir | 401.4 ms | 279.2 ms | 1.79 → 1.25 |
| json | 910.5 ms | 727.2 ms | 2.28 → 1.83 |
| chacha20 | 736.9 ms | 601.4 ms | 2.92 → 2.38 |
| Goose's sixteen | | | geometric mean 2.18 → 2.16 (sum 2.56 → 2.49, calc 1.49 → 1.43, sexp 2.00 → 1.94) |

All general, all under `opt = "speed"` on a host but the first two
(docs/passes.md §5, docs/host.md §17, docs/simd.md §5.2):

- **A slice's length is bounded on a host** (2^57 bytes of address space
  over the element's size) and an `add`'s exact interval is kept up to
  2^61: an index below a length plus a constant no longer keeps its
  overflow check (`i += 1` in every scanning loop).
- **Each slice's length is an interval of the analysis's state on a
  host**, narrowed through any register equal to it: the check an outer
  loop's `V.load` made proves the inner loop's.
- **One splat for a split vector**, copies of it for the other parts (the
  FIR filter's tap was four `dup`s).
- **Jump threading** (`pass_thread`): `a || b` and `a && b` no longer test
  their boolean again where the halves meet; a path that knows it goes
  straight on, and a comparison branches on its flags (`cmp; b.ne`
  where there were `cset`, `mov` and three `cbz`).
- **CSE of a slice's length and of a repeated check** within a block, then
  the range analysis once more on the function, quietly: a step of the
  convolution (nine loads, a store) made 38 checks, now 15.

Test: `test/testing/host/speed`'s `threaded_conditions`,
`repeated_checks` and `repeated_check_traps` (natively), the bench
scripts' check modes (17 Goose ports, the kernels, bench/host/speed) on
macOS, those programs and seven Goose ports on x86-64 under QEMU, and the
whole suite.

## Phase 5 optimiser tasks

Every miss, by what would close it, the gap on the Mac as its budget
(Mote's time over the other's now → the gate):

1. **Auto-vectorisation of scalar loops** (or std.simd in the ports):
   blur 18.88 → 1.20 (clang turns the 3×3 stencil into NEON; Mote's loop
   is scalar), particles 1.75 → 1.20.
2. **Bounds checks over loop indices: induction facts, relations between
   two registers (`i + k < len − 16` from the loop's own bounds), or loop
   versioning with one check per block**: conv2d 1.38 → 1.10 (fifteen
   checks a step left: ten bounds checks, for the nine loads and the store,
   three overflow checks of `r + x` and two of a length), fir 1.25 → 1.10 (one check and a short constant
   loop a tap, which clang unrolls), scene 2.54, graph 1.41.
3. **Compare chains on one value as a jump table or a binary search**
   (`if`/`else if` and `match` on a byte lower to a chain today): json
   1.83 → 1.20, interp 2.00, calc 1.43, sexp 1.94 (their dispatch on a
   byte or a tag).
4. **ChaCha20: a block at a time** (the xor of 64 bytes as std.simd or
   words instead of a checked byte loop, the double round unrolled with
   the sixteen words in registers across blocks): chacha20 2.38 → 1.20.
5. **Load combining and inlining of small helpers**: words 3.05 → 1.20
   (`hash_le64` is eight checked byte loads and a call), sha256 1.22 →
   1.20 (the message words a byte at a time; clang: `ld4`/`rev`).
6. **A cheaper push** (a growing array's push reloads its region's base,
   compares with the limit and stores the top and the length, about 15
   instructions where Goose's C has 3): sum 2.49, strlist 1.55, push 1.26,
   respond 2.41 → 1.20.
7. **Calls and recursion** (no recursion unrolled, every calling function
   saving its registers with moves): bintrees 2.35, tree 1.38, records
   1.61, lru 1.83 → 1.20.
8. **The serial f64 loop** of the threaded Mandelbrot: 1.20 → under 1.20
   (the threads, spawns and queues are within a millisecond of Goose's).
9. **The two speeds of a Mote image's passes** (above): find what flips
   the FIR filter between 4.7 and 6.3 ms a pass, and chacha20's spread of
   15 % against C's 0.5 %; budget: Mote's spread within mote bench's 5 %.

The x86-64 rows, when measured, add their own budgets (task 69's analysis
in bench/goose/results.md names three more for that backend: scratch
registers never allocated, no XMM register across a call, memory
operands).
