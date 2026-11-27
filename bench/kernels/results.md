# std's kernels against clang -O2 (Phase 4 task 77)

*Re-measured by task 87 (2026-11-27, a quieter Mac, after task 88's std.tls and task 87's optimiser work): crc32 1.00, sha256 1.22, chacha20 2.38; bench/host/results.md has the table. What follows is task 77's record.*

The Done line: "the CRC32, ChaCha20 and SHA-256 kernels from std within
20 % of clang -O2". Each kernel is std's own code, called as a program
calls it (`bench/kernels/NAME.mt`), against the same algorithm written as
portable C (`bench/kernels/c/NAME.c`, no intrinsics), both built and run
natively on the same Mac at the same time (docs/host.md §17):

| kernel | std code | C counterpart |
|---|---|---|
| crc32 | `std.math.crc32.update`: a byte at a time through the table of 256 words | the same loop and table |
| chacha20 | `std.tls.chacha20_xor` (RFC 8439 §2.4; checked against §2.3.2's block and §2.4.2's ciphertext on the host): the block function over a `[u32; 16]` with the quarter round by index, the block serialised, xored a byte at a time | the RFC's reference structure, the same |
| sha256 | `std.crypto.sha256.digest_of`: `update` a byte at a time into the block buffer (the fill count a local), `compress` (FIPS 180-4, the schedule as its last sixteen words, W_t named once), `finish` | the same |

Command: `sh bench/kernels/run.sh ./mote . compare` (`UPDATE=1` rewrites
the table at the end; `RUNS=N` the runs kept, default 7, Mote's and
C's alternating; `ONLY="sha256"` some kernels).

## The result

**crc32 passes (1.00), sha256 sits on the gate (1.21 in the run below:
a miss; 1.19 in the run before it with the same code, and between 1.16
and 1.27 over the session's runs), chacha20 misses by 3×.** The table at
the end is the last run, which `UPDATE=1` wrote.

**The machine was not quiet.** Every run below shared the Mac with other
agents' test suites (the load average is in the table's header); single
times moved by up to ±30 % between runs on both sides. `run.sh` alternates
Mote's and C's runs and keeps each side's best, which keeps the ratios far
steadier than the times, but a ratio near the gate (SHA-256's) can land on
either side of 1.20 from run to run: treat it as 1.2 ± 0.05.

## Before and after

The first measurements, with this tree as task 77 started (the same
programs and C, same machine, same day, quieter: load about 6):

| kernel | before | after |
|---|---:|---:|
| crc32 | 1.54 (2808 / 1827 ms) | 1.00 |
| chacha20 | 9.95 (2459 / 247 ms) | 2.99 |
| sha256 | did not build: `compress` is `#[checkfree]` and on a 64-bit host no `usize` index was proven; once that was fixed, 4.79 (1996 / 417 ms) | 1.21 |

What closed the gaps, all general (docs/host.md §17, docs/passes.md §5,
§9), in the order they mattered:

- **check elimination over 64-bit registers** (`src/opt.c`): on a host
  every index is a `usize`, and the range analysis tracked only 32 bits,
  so every bounds check of every loop stayed (and a `#[checkfree]` kernel
  was refused). It also removes checks of `u64` arithmetic on the parts
  (the RV32 and Cortex-M timer code: 60-odd golden files moved, all to
  fewer cycles or bytes).
- **inlining for speed** (`OPT_INLINE_SPEED`, 64): `rotr`, `cc_rotl` and
  `cc_qr` were calls in the hot loops; and **the checks again** after
  inlining.
- **selector folds**: rotates (`ror`, and `eor … ror #k`), shifted
  operands, `bic`, register-offset and immediate-offset addressing, an
  index cast folded into `uxtw`, no re-extension of narrow `and`/`or`/`xor`.
- **the speed passes**: LICM from every block of a loop, loop rotation,
  forwarding of values through memory within a block and dead stores
  (ChaCha20's sixteen state words live in registers through each double
  round), copy propagation, CSE, sinking producers next to their folding
  readers, and spill weights by loop depth in the allocator.
- **std.crypto.sha256, tidied** (both sides changed alike, `c/sha256.c`
  mirrors it): `update` keeps the fill count in a local while the bytes go
  in, and `compress` names W_t once (`var wt = w[i & 15]`, the schedule's
  new word kept in a register). The first stored and reloaded a field for
  every byte (a store-to-load forward on the loop's critical path); clang
  promotes such a field to a register across the loop, Mote has no
  scalar promotion across blocks (its forwarding is per block), so the
  natural local form is what std now says.

## What is left

- **chacha20 misses, by about 3×.** clang keeps the sixteen words in
  registers, as Mote now does within a double round (its memory
  forwarding: sixteen loads and sixteen stores per double round remain,
  where clang has none), but clang also vectorises the serialisation and
  the 64-byte xor (NEON `eor.16b`), and std.tls's xor is a byte at a time
  under a `j < 64 && off + j < data.len()` test with a checked `usize` add
  and two bounds checks per byte, which the range analysis cannot prove
  (they relate two registers). Closing it needs what this task does not
  build: auto-vectorisation (or std.simd, task 77's other half, used by
  the kernel), relational bounds facts or a block-wise xor in std, loop
  unrolling with scalar replacement of the state array, and promotion
  across blocks.
- **sha256** sits at the gate: the remaining instructions against clang
  are the message words loaded a byte at a time (clang: `ld4.16b`), `maj`
  in five operations (clang: four), and the byte loop's `uxtb` and
  reloaded buffer base.
- **crc32** is clang's loop instruction for instruction but one (`uxtb`
  before the `eor` against clang's `and` after it, the same latency).

<!-- run.sh: from here to the end mark, written by UPDATE=1 sh bench/kernels/run.sh MOTE ROOT compare -->
| | |
|---|---|
| when | 2026-11-26 02:07 |
| machine | Mac17,3, Apple M5, macOS 27.3 |
| host | macos-aarch64, `mote build --host macos-aarch64`, `bench/kernels/mote.toml` (`opt = "speed"`) |
| C compiler | Apple clang version 21.0.0 (clang-2100.4.1.1), `-std=c11 -O2` |
| timing | the kernel's passes only, by the program's own monotonic clock; best of 15 runs after a warm-up, the two sides alternating; the load average when it started: 9.09 8.43 7.29 |

| kernel | size | Mote ms | C ms | ratio | gate (≤ 1.20) |
|---|---|---:|---:|---:|---|
| crc32 | 64 MB x 16 | 3612.2 | 3598.3 | 1.00 | PASS |
| chacha20 | 64 MB x 4 | 1602.5 | 536.4 | 2.99 | MISS |
| sha256 | 64 MB x 2 | 884.2 | 733.4 | 1.21 | MISS |
<!-- run.sh: end -->
