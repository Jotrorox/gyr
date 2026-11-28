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
| when | 2026-11-28 19:52 to 20:20 |
| machine | Mac17,3, Apple M5, 10 CPUs, macOS 27.3 |
| Mote | mote 0.0.0 (8ea4705ce611), `mote build --host macos-aarch64` (`opt = "speed"`) |
| C | Apple clang version 21.0.0 (clang-2100.4.1.1): `-std=c11 -O2` |
| C++ | Apple clang version 21.0.0 (clang-2100.4.1.1): `-std=c++20 -O2` |
| Goose | goose v2026.4-86-g1838de45 (runtime 68cc5acec0ef), its C built by the C compiler above with `-O2` |
| timing | 20 runs a side after two warm-ups, the sides taking turns; the median; a spread over 5 % is NOISY (mote bench's rule); load average 6.85 8.02 10.15 before, 7.91 8.40 8.75 after |

Kernels against portable C (gate ≤ 1.20; the kernel's own clock):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| crc32 | 64 MB x 16 | 2463.5 | 2477.2 | 0.99 | 1.01 | NOISY (PASS by medians and by minima) | 5.1 % / 5.1 % | C, clang -O2 |
| chacha20 | 64 MB x 4 | 359.4 | 351.7 | 1.02 | 1.03 | NOISY (PASS by medians and by minima) | 20.8 % / 14.1 % | C, clang -O2 |
| sha256 | 64 MB x 2 | 531.1 | 472.1 | 1.12 | 1.08 | NOISY (PASS by medians and by minima) | 15.3 % / 15.3 % | C, clang -O2 |
| json | 32 MB x 16 | 591.1 | 593.0 | 1.00 | 0.99 | NOISY (PASS by medians and by minima) | 68.3 % / 74.6 % | C, clang -O2 |

std.simd against hand-written intrinsics C (gate ≤ 1.10; fir and conv2d by their own clock, the line counter as a process reading its file):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| lines | 1073741824 bytes | 97.2 | 92.2 | 1.05 | 1.05 | NOISY (PASS by medians and by minima) | 57.4 % / 65.2 % | C, NEON/AVX2 intrinsics |
| fir | 4194304 x 48 | 344.0 | 338.8 | 1.02 | 1.04 | NOISY (PASS by medians and by minima) | 12.0 % / 16.9 % | C, NEON/AVX2 intrinsics |
| conv2d | 2048x2048 x 400 | 794.3 | 768.5 | 1.03 | 1.02 | NOISY (PASS by medians and by minima) | 21.0 % / 32.1 % | C, NEON/AVX2 intrinsics |

Goose's benchmarks against Goose (≤ 1.20, task 71's line; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 443.2 | 415.2 | 1.07 | 1.06 | NOISY (PASS by medians and by minima) | 39.6 % / 107.2 % | Goose sum.goose |
| push | N = 64000000 | 221.8 | 202.7 | 1.09 | 1.10 | NOISY (PASS by medians and by minima) | 16.9 % / 15.3 % | Goose push.goose |
| strlist | N = 8000000 | 376.2 | 380.0 | 0.99 | 0.99 | NOISY (PASS by medians and by minima) | 11.1 % / 11.1 % | Goose strlist.goose |
| records | N = 16000000 | 484.5 | 436.0 | 1.11 | 1.10 | NOISY (PASS by medians and by minima) | 8.4 % / 8.2 % | Goose records_var.goose |
| tree | N = 24 | 617.1 | 523.9 | 1.18 | 1.18 | NOISY (PASS by medians and by minima) | 9.2 % / 7.4 % | Goose tree.goose |
| interp | N = 24 | 74.4 | 68.0 | 1.09 | 1.14 | NOISY (PASS by medians and by minima) | 10.1 % / 21.4 % | Goose interp.goose |
| graph | N = 2000000 | 712.7 | 649.7 | 1.10 | 1.07 | NOISY (PASS by medians and by minima) | 13.5 % / 7.9 % | Goose graph_csr.goose |
| words | N = 16000000 | 997.7 | 873.2 | 1.14 | 1.14 | NOISY (PASS by medians and by minima) | 5.1 % / 5.0 % | Goose words.goose |
| particles | N = 4000000 | 1186.5 | 942.7 | 1.26 | 1.27 | NOISY (MISS by medians and by minima) | 42.0 % / 22.1 % | Goose particles_scalar.goose |
| sexp | N = 300000 | 1769.8 | 1444.5 | 1.23 | 1.20 | NOISY (medians MISS, minima PASS) | 43.2 % / 64.6 % | Goose sexp.goose |
| lru | N = 32000000 | 1924.8 | 1469.5 | 1.31 | 1.33 | NOISY (MISS by medians and by minima) | 86.2 % / 44.6 % | Goose lru.goose |
| scene | N = 16 | 503.5 | 399.8 | 1.26 | 1.25 | NOISY (MISS by medians and by minima) | 10.9 % / 13.4 % | Goose scene.goose |
| calc | N = 1600000 | 705.1 | 602.6 | 1.17 | 1.16 | NOISY (PASS by medians and by minima) | 49.9 % / 39.8 % | Goose calc.goose |
| bintrees | N = 19 | 286.4 | 278.7 | 1.03 | 1.00 | NOISY (PASS by medians and by minima) | 23.9 % / 35.9 % | Goose bintrees.goose |
| respond | N = 1600000 | 680.9 | 594.4 | 1.15 | 1.20 | NOISY (PASS by medians and by minima) | 45.8 % / 38.0 % | Goose respond_stream.goose |
| blur | N = 8192 | 381.2 | 318.9 | 1.20 | 1.24 | NOISY (medians PASS, minima MISS) | 23.6 % / 20.9 % | Goose blur.goose |
| mandel | N = 20000, threads | 55.0 | 45.2 | 1.22 | 1.10 | NOISY (medians MISS, minima PASS) | 36.4 % / 54.3 % | Goose 23_mandelbrot_threads.goose |

Against idiomatic C++ (no gate: faster or slower, written down; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 443.2 | 476.9 | 0.93 | 0.92 | NOISY (faster by medians and by minima) (flat: information) | 39.6 % / 48.6 % | C++ vector (flat) |
| push | N = 64000000 | 221.8 | 279.7 | 0.79 | 0.81 | NOISY (faster by medians and by minima) (flat: information) | 16.9 % / 26.0 % | C++ vector, indices (flat) |
| strlist | N = 8000000 | 376.2 | 428.9 | 0.88 | 0.87 | NOISY (faster by medians and by minima) | 11.1 % / 11.4 % | C++ vector<string> (alloc) |
| records | N = 16000000 | 484.5 | 929.3 | 0.52 | 0.51 | NOISY (faster by medians and by minima) | 8.4 % / 4.0 % | C++ virtual + unique_ptr (alloc) |
| tree | N = 24 | 617.1 | 1129.1 | 0.55 | 0.55 | NOISY (faster by medians and by minima) | 9.2 % / 8.0 % | C++ unique_ptr (alloc) |
| interp | N = 24 | 74.4 | 105.1 | 0.71 | 0.70 | NOISY (faster by medians and by minima) | 10.1 % / 16.1 % | C++ virtual + unique_ptr (alloc) |
| graph | N = 2000000 | 712.7 | 1669.6 | 0.43 | 0.41 | NOISY (faster by medians and by minima) | 13.5 % / 3.0 % | C++ vector<vector> (alloc) |
| words | N = 16000000 | 997.7 | 2418.8 | 0.41 | 0.42 | NOISY (faster by medians and by minima) | 5.1 % / 7.4 % | C++ unordered_map<string> (alloc) |
| particles | N = 4000000 | 1186.5 | 1028.0 | 1.15 | 1.17 | NOISY (slower by medians and by minima) (flat: information) | 42.0 % / 17.0 % | C++ AoS, elementwise (flat) |
| sexp | N = 300000 | 1769.8 | 2376.2 | 0.74 | 0.77 | NOISY (faster by medians and by minima) | 43.2 % / 54.6 % | C++ unique_ptr + string (alloc) |
| lru | N = 32000000 | 1924.8 | 6711.8 | 0.29 | 0.27 | NOISY (faster by medians and by minima) | 86.2 % / 59.8 % | C++ list + unordered_map (alloc) |
| scene | N = 16 | 503.5 | 605.7 | 0.83 | 0.86 | NOISY (faster by medians and by minima) | 10.9 % / 14.6 % | C++ unique_ptr children (alloc) |
| calc | N = 1600000 | 705.1 | 15506.9 | 0.05 | 0.05 | NOISY (faster by medians and by minima) | 49.9 % / 28.3 % | C++ unique_ptr + exceptions (alloc) |
| bintrees | N = 19 | 286.4 | 2202.5 | 0.13 | 0.12 | NOISY (faster by medians and by minima) | 23.9 % / 15.7 % | C++ new/delete (alloc) |
| respond | N = 1600000 | 680.9 | 1236.1 | 0.55 | 0.58 | NOISY (faster by medians and by minima) | 45.8 % / 27.4 % | C++ DTO + string (alloc) |
| blur | N = 8192 | 381.2 | 2461.7 | 0.15 | 0.16 | NOISY (faster by medians and by minima) (flat: information) | 23.6 % / 67.1 % | C++ flat indexing (flat) |
| orderbook | N = 20000000 | 569.1 | 1513.2 | 0.38 | 0.38 | NOISY (faster by medians and by minima) | 31.1 % / 10.4 % | C++ map + list + unordered_map (alloc) |

<!-- run.sh: macos-aarch64 end -->

<!-- run.sh: linux-x86_64 from here to its end mark, written by UPDATE=1 sh bench/host/run.sh MOTE ROOT compare -->
| | |
|---|---|
| when | 2026-11-28 17:20 to 17:41 |
| machine | 13th Gen Intel(R) Core(TM) i9-13900HX, 8 CPUs, Debian GNU/Linux 13 (trixie), kernel 7.0.2-6-pve |
| Mote | mote 0.0.0 (399d8292, branch m19-integrate), `mote build --host linux-x86_64` (`opt = "speed"`) |
| C | Debian clang version 19.1.7 (3+b1): `-std=c11 -O2` -mavx2 for the intrinsics |
| C++ | Debian clang version 19.1.7 (3+b1): `-std=c++20 -O2` |
| Goose | goose v2026.4-86-g1838de45 (runtime 68cc5acec0ef), its C built by the C compiler above with `-O2` |
| timing | 20 runs a side after two warm-ups, the sides taking turns; the median; a spread over 5 % is NOISY (mote bench's rule); load average 2.18, 0.87, 0.55 before, 2.55, 2.20, 1.53 after |

Kernels against portable C (gate ≤ 1.20; the kernel's own clock):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| crc32 | 64 MB x 16 | 1433.5 | 1536.6 | 0.93 | 0.93 | **PASS** (≤ 1.20) | 1.3 % / 0.8 % | C, clang -O2 |
| chacha20 | 64 MB x 4 | 307.5 | 292.5 | 1.05 | 1.05 | **PASS** (≤ 1.20) | 3.0 % / 1.9 % | C, clang -O2 |
| sha256 | 64 MB x 2 | 455.6 | 422.8 | 1.08 | 1.12 | NOISY (PASS by medians and by minima) | 1.5 % / 6.1 % | C, clang -O2 |
| json | 32 MB x 16 | 517.0 | 514.8 | 1.00 | 1.01 | NOISY (PASS by medians and by minima) | 5.2 % / 7.8 % | C, clang -O2 |

std.simd against hand-written intrinsics C (gate ≤ 1.10; fir and conv2d by their own clock, the line counter as a process reading its file):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| lines | 1073741824 bytes | 89.4 | 91.8 | 0.97 | 0.98 | NOISY (PASS by medians and by minima) | 5.3 % / 5.3 % | C, NEON/AVX2 intrinsics |
| fir | 4194304 x 48 | 204.5 | 187.6 | 1.09 | 1.10 | NOISY (PASS by medians and by minima) | 3.2 % / 6.4 % | C, NEON/AVX2 intrinsics |
| conv2d | 2048x2048 x 400 | 504.1 | 483.4 | 1.04 | 1.06 | NOISY (PASS by medians and by minima) | 7.3 % / 11.0 % | C, NEON/AVX2 intrinsics |

Goose's benchmarks against Goose (≤ 1.20, task 71's line; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 517.7 | 522.2 | 0.99 | 1.02 | NOISY (PASS by medians and by minima) | 11.4 % / 12.2 % | Goose sum.goose |
| push | N = 64000000 | 248.4 | 230.4 | 1.08 | 1.08 | NOISY (PASS by medians and by minima) | 5.7 % / 3.7 % | Goose push.goose |
| strlist | N = 8000000 | 315.6 | 329.6 | 0.96 | 0.95 | NOISY (PASS by medians and by minima) | 8.7 % / 1.9 % | Goose strlist.goose |
| records | N = 16000000 | 496.9 | 470.3 | 1.06 | 1.05 | NOISY (PASS by medians and by minima) | 11.7 % / 12.1 % | Goose records_var.goose |
| tree | N = 24 | 737.2 | 649.7 | 1.13 | 1.14 | NOISY (PASS by medians and by minima) | 3.0 % / 6.2 % | Goose tree.goose |
| interp | N = 24 | 68.8 | 57.0 | 1.21 | 1.13 | NOISY (medians MISS, minima PASS) | 12.5 % / 6.6 % | Goose interp.goose |
| graph | N = 2000000 | 755.5 | 612.8 | 1.23 | 1.26 | NOISY (MISS by medians and by minima) | 17.8 % / 20.3 % | Goose graph_csr.goose |
| words | N = 16000000 | 1219.7 | 1012.8 | 1.20 | 1.21 | **MISS** (≤ 1.20) | 2.3 % / 2.9 % | Goose words.goose |
| particles | N = 4000000 | 1328.2 | 1234.9 | 1.08 | 1.07 | **PASS** (≤ 1.20) | 1.8 % / 3.0 % | Goose particles_scalar.goose |
| sexp | N = 300000 | 1627.0 | 1350.9 | 1.20 | 1.20 | **MISS** (≤ 1.20) | 1.2 % / 1.5 % | Goose sexp.goose |
| lru | N = 32000000 | 2058.7 | 1573.6 | 1.31 | 1.31 | **MISS** (≤ 1.20) | 4.7 % / 2.4 % | Goose lru.goose |
| scene | N = 16 | 588.4 | 513.9 | 1.14 | 1.16 | NOISY (PASS by medians and by minima) | 3.1 % / 16.1 % | Goose scene.goose |
| calc | N = 1600000 | 615.0 | 530.2 | 1.16 | 1.16 | NOISY (PASS by medians and by minima) | 59.1 % / 53.8 % | Goose calc.goose |
| bintrees | N = 19 | 228.1 | 286.1 | 0.80 | 0.75 | NOISY (PASS by medians and by minima) | 92.4 % / 85.2 % | Goose bintrees.goose |
| respond | N = 1600000 | 493.1 | 394.4 | 1.25 | 1.24 | NOISY (MISS by medians and by minima) | 10.1 % / 12.2 % | Goose respond_stream.goose |
| blur | N = 8192 | 397.1 | 331.0 | 1.20 | 1.19 | NOISY (PASS by medians and by minima) | 6.3 % / 6.3 % | Goose blur.goose |
| mandel | N = 20000, threads | 30.9 | 27.8 | 1.11 | 1.14 | NOISY (PASS by medians and by minima) | 6.3 % / 10.3 % | Goose 23_mandelbrot_threads.goose |

Against idiomatic C++ (no gate: faster or slower, written down; whole processes):

| row | size | Mote ms | other ms | ratio | ratio of minima | verdict | spread Mote / other | against |
|---|---|---:|---:|---:|---:|---|---|---|
| sum | N = 128000000 | 517.7 | 663.3 | 0.78 | 0.78 | NOISY (faster by medians and by minima) (flat: information) | 11.4 % / 9.6 % | C++ vector (flat) |
| push | N = 64000000 | 248.4 | 392.2 | 0.63 | 0.64 | NOISY (faster by medians and by minima) (flat: information) | 5.7 % / 7.6 % | C++ vector, indices (flat) |
| strlist | N = 8000000 | 315.6 | 599.1 | 0.53 | 0.53 | NOISY (faster by medians and by minima) | 8.7 % / 5.1 % | C++ vector<string> (alloc) |
| records | N = 16000000 | 496.9 | 1026.6 | 0.48 | 0.47 | NOISY (faster by medians and by minima) | 11.7 % / 7.9 % | C++ virtual + unique_ptr (alloc) |
| tree | N = 24 | 737.2 | 1388.0 | 0.53 | 0.53 | faster | 3.0 % / 1.9 % | C++ unique_ptr (alloc) |
| interp | N = 24 | 68.8 | 153.9 | 0.45 | 0.42 | NOISY (faster by medians and by minima) | 12.5 % / 16.8 % | C++ virtual + unique_ptr (alloc) |
| graph | N = 2000000 | 755.5 | 1569.5 | 0.48 | 0.47 | NOISY (faster by medians and by minima) | 17.8 % / 5.4 % | C++ vector<vector> (alloc) |
| words | N = 16000000 | 1219.7 | 2992.1 | 0.41 | 0.41 | faster | 2.3 % / 4.1 % | C++ unordered_map<string> (alloc) |
| particles | N = 4000000 | 1328.2 | 1254.8 | 1.06 | 1.06 | NOISY (slower by medians and by minima) (flat: information) | 1.8 % / 6.4 % | C++ AoS, elementwise (flat) |
| sexp | N = 300000 | 1627.0 | 2691.8 | 0.60 | 0.60 | faster | 1.2 % / 1.4 % | C++ unique_ptr + string (alloc) |
| lru | N = 32000000 | 2058.7 | 5499.2 | 0.37 | 0.37 | faster | 4.7 % / 2.4 % | C++ list + unordered_map (alloc) |
| scene | N = 16 | 588.4 | 1043.1 | 0.56 | 0.58 | NOISY (faster by medians and by minima) | 3.1 % / 5.1 % | C++ unique_ptr children (alloc) |
| calc | N = 1600000 | 615.0 | 1852.9 | 0.33 | 0.33 | NOISY (faster by medians and by minima) | 59.1 % / 88.3 % | C++ unique_ptr + exceptions (alloc) |
| bintrees | N = 19 | 228.1 | 2177.8 | 0.10 | 0.11 | NOISY (faster by medians and by minima) | 92.4 % / 49.5 % | C++ new/delete (alloc) |
| respond | N = 1600000 | 493.1 | 701.6 | 0.70 | 0.70 | NOISY (faster by medians and by minima) | 10.1 % / 7.2 % | C++ DTO + string (alloc) |
| blur | N = 8192 | 397.1 | 374.0 | 1.06 | 1.06 | NOISY (slower by medians and by minima) (flat: information) | 6.3 % / 5.9 % | C++ flat indexing (flat) |
| orderbook | N = 20000000 | 532.7 | 1157.4 | 0.46 | 0.46 | NOISY (faster by medians and by minima) | 6.7 % / 6.2 % | C++ map + list + unordered_map (alloc) |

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
