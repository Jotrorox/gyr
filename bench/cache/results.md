# The build-time gates (docs/cache.md §7)

Written by `UPDATE=1 sh bench/cache/run.sh`, a section per machine.

## 13th Gen Intel(R) Core(TM) i9-13900HX, Linux x86_64

The x86-64 timing box (an unprivileged Debian 13 container on P-cores
8-15). 2026-11-26, mote 0.0.0 of this branch before its last three
changes (the root pass's summaries, then its entries, allocated as they
grow; a span of another program's files decoded as none), built by
clang 19.1.
The project: 190 modules, 100516 lines (bench/cache/gen.sh).

| what | ms | gate |
| --- | ---: | --- |
| clean build (no .mote/cache) | 1188 | ≤ 8000, within |
| one-file edit rebuilt, cache warm | 1107 | ≤ 2000, within |
| mote check, cache warm | 311 | ≤ 300, OVER |
| build without the cache | 1177 | |
| mote check without the cache | 389 | |
| mote check, cache cold (writes it) | 412 | |

The edit's report: `cache: 194 hit, 1 computed, 0 poisoned, 1 not cached`.

After the two allocation changes (the third does not touch a warm
check's path), the same box and project, `time mote check .` by hand
(the cache warm, five runs): 258, 261, 253, 282, 277 ms, median 261 ms,
within the gate; without the cache, after the first of them: 343, 337,
358 ms. The script could not be run again there: the SSH
key's agent was locked when the run was due, so this section is not the
script's output for the committed code.

## Apple M5, Darwin arm64

2026-11-27, mote 0.0.0 (0236d330e91a-dirty), built by Apple clang version 21.0.0 (clang-2100.4.1.1).
The project: 190 modules, 100516 lines (bench/cache/gen.sh).

| what | ms | gate |
| --- | ---: | --- |
| clean build (no .mote/cache) | 656 | ≤ 8000, within |
| one-file edit rebuilt, cache warm | 529 | ≤ 2000, within |
| mote check, cache warm | 175 | ≤ 300, within |
| build without the cache | 654 | |
| mote check without the cache | 277 | |
| mote check, cache cold (writes it) | 335 | |

The edit's report: `cache: 194 hit, 1 computed, 0 poisoned, 1 not cached`.

