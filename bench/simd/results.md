# The SIMD line counter (Phase 4 task 77, docs/simd.md §11)

Measured by `UPDATE=1 sh bench/simd/run.sh MOTE . ` on 2026-11-26:
macos-aarch64, Apple M5; Apple clang version 21.0.0 (clang-2100.4.1.1). The newlines of a 1073741824-byte file
(lines of 75 bytes) read from stdin a mebibyte at a time, the file in the
page cache; 14 interleaved rounds, each the best of 5 runs of C and then
of Mote (bench/simd/wall.c): the best round of each below.

| program | wall (s) | user (s) | sys (s) |
|---|---|---|---|
| C, NEON/AVX2 intrinsics, clang -O2 (bench/simd/count_lines.c) | 0.0550 | 0.0098 | 0.0444 |
| Mote, #[dispatch] over simd<u8, 64> (bench/simd/count_lines.mt) | 0.0576 | 0.0124 | 0.0443 |

Mote / C = **1.047** (the median rounds: 0.0560 s and 0.0585 s, 1.045):
the gate is 1.10 on the best, **PASS**.

| image | bytes |
|---|---|
| linux-x86_64 static ELF, three bodies (avx2, sse42, sse2) | 4096 (gate: 4096) |
| linux-aarch64 static ELF, two bodies (dotprod, neon) | 4096 |
| macos-aarch64 Mach-O, two bodies | 16848 |

## How the Done line was adapted

Phase 4 task 77's Done line asks for the line counter "within 10 % of a
hand-written AVX2 C version on a 1 GB file". The development machine is
an Apple-silicon Mac, so the measured comparison is the AArch64 one: the
Mote program's `dotprod` body (the one an M-series CPU picks) against the
same algorithm with NEON intrinsics, both read a mebibyte at a time from
a 1 GiB file in the page cache. The x86-64 half is built and checked here
but not timed:

- the linux-x86_64 image carries the three bodies (avx2, sse42, sse2) and
  fits the concept's 4 KB (the table above; `test/simd/run.sh` checks the
  size and finds each body's instructions in the listing);
- the three bodies' kernel runs correctly as an x86-64 image under QEMU in
  an amd64 container (`MOTE_CONTAINER_AMD64=... sh test/simd/run.sh`,
  `test/simd/x86_smoke.mt`, each body first in turn);
- the timing against `count_lines.c` built with `clang -O2 -mavx2` was
  deferred to an x86-64 machine; task 69 took it (below).

## On x86-64 (Phase 4 task 69)

Measured by `ROUNDS=20 sh bench/simd/run.sh MOTE . x86` on 2026-11-26 on
an Intel Core i9-13900HX (a Debian 13.6 container pinned to P-cores 8-15,
kernel 7.0.2), Debian clang 19.1.7, the machine otherwise idle (load
average 0.8-0.9); the 1 GiB file in the page cache, the avx2 body (the one
this CPU picks). Three runs, the best rounds:

| run | C, AVX2 intrinsics, clang -O2 -mavx2 (wall, user, sys s) | Mote (wall, user, sys s) | Mote / C, best | median round |
|---|---|---|---:|---:|
| 1 | 0.0877, 0.0159, 0.0717 | 0.0971, 0.0250, 0.0719 | 1.107 | 1.084 |
| 2 | 0.0870, 0.0130, 0.0738 | 0.0969, 0.0309, 0.0658 | 1.114 | 1.105 |
| 3 | 0.0853, 0.0140, 0.0711 | 0.0964, 0.0268, 0.0694 | 1.130 | 1.116 |

**MISS**: 1.11-1.13 against the gate's 1.10 (not moved; recorded). The
`sys` time, `read(2)` copying the page cache, is the same on both sides;
the difference is the counting (`user`, 25-31 ms against 13-16 ms). The
avx2 body's inner loop (`mote build --host linux-x86_64 --asm
bench/simd/count_lines.mt`) does per 64 bytes the same vector work as C
(two `vmovdqu`, two `vpcmpeqb`, two `vpsubb`) and also: `V.load`'s two
bounds checks (`cmp`/`jae` each), and the loop's `k < 255 && i +% 64 <= n`,
which the IR keeps as a boolean that each half sets (`setb`, `movzx`) and
a `test` at the join tests, where clang branches straight on the compares.
What would close it: the same range facts over `usize` (docs/passes.md
§5) that would remove the checks on AArch64, and branching a short-circuit
condition's halves to their targets in the IR (jump threading). The image
fits the concept's 4 KB with its three bodies (4096 bytes).

## Where the time goes

Both programs spend most of their wall time in `read(2)` copying the
page cache into the buffer (the `sys` column), and that copy is faster
into a page-aligned buffer: C's linker put `buf` on a 16 KB page, Mote's
`BUF` sat 40 bytes into one, which cost Mote about 10 % of `sys` until
the AArch64 backend started laying a static of a page or more on a page
(src/a64.c, src/a64_out.c's `realign_bss`). The counting itself (`user`)
is the rest of the difference: the vector work per 64 bytes is the same
instructions in both (four `ldr q` at offsets, four `cmeq`, four `udot`
or `sub`), but each Mote step also keeps `V.load`'s bounds check, two
compare-and-branch pairs (the range analysis tracks no 64-bit index on a
host, docs/passes.md §5; a check against an immediate is one `cmp #imm`
since this task). The machine had other work running while these were
taken (hence the interleaved rounds); the spread between rounds is wider
than the difference measured.
