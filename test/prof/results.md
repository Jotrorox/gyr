# mote prof's overhead (docs/prof.md §7)

Phase 4 task 84's Done line: "the profiler's own overhead under 3 %,
measured". `sh test/prof/overhead.sh MOTE ROOT` (with `UPDATE=1` it
writes its line here): test/prof/lines.mt, the line counter's kernel over
a mebibyte in memory, built plain and as a profiling image (`mote build
--prof`), each run 15 times, interleaved, the wall clock of each run by
bench/simd/wall.c; the best of each and the difference, the medians'
difference too, and how many samples the profiled run took. A machine
measures only its own host's images, natively.

| machine | host | source | samples | plain | profiled | overhead (best) | overhead (median) | under 3 % |
|---|---|---|---|---|---|---|---|---|
| Apple M5, macOS 27.3 | macos-aarch64 | timer ITIMER_PROF at 1000 Hz | 581 (404 a second) | 1.1645 s | 1.1476 s | -1.45 % | +0.95 % | PASS |
| Apple M5, macOS 27.3 | macos-aarch64 | timer ITIMER_PROF at 4000 Hz | 908 (568 a second) | 1.3079 s | 1.3122 s | +0.33 % | -1.07 % | PASS |
| mote-perf: KVM VM, 4 E-cores of an i9-13900HX, Debian 13, kernel 6.12 | linux-x86_64 | perf cpu-clock at 1000 Hz | 2127 (999 a second) | 2.1170 s | 2.1423 s | +1.20 % | +1.73 % | PASS |
| mote-perf: KVM VM, 4 E-cores of an i9-13900HX, Debian 13, kernel 6.12 | linux-x86_64 | timer ITIMER_PROF at 1000 Hz | 528 (249 a second) | 2.1168 s | 2.1185 s | +0.08 % | +0.09 % | PASS |
| mote-perf: KVM VM, 4 E-cores of an i9-13900HX, Debian 13, kernel 6.12 | linux-x86_64 | perf cpu-clock at 4000 Hz | 8646 (3997 a second) | 2.1166 s | 2.1712 s | +2.58 % | +3.07 % | PASS |
| mote-win: KVM VM, 4 vCPUs, Windows Server 2025 (by hand, 2026-11-28) | windows-x86_64 | timer SuspendThread at 1000 Hz | 646 | 0.6899 s | 0.7121 s | +3.22 % | +3.78 % | FAIL |
| mote-win: KVM VM, 4 vCPUs, Windows Server 2025 (by hand, 2026-11-28) | windows-x86_64 | timer SuspendThread at 500 Hz (its default) | 343 | 0.6923 s | 0.7051 s | +1.85 % | +1.40 % | PASS |

Measured 2026-11-27. At the default rate (1000 Hz asked) every line is
under 3 %; the Mac's differences are within its runs' noise (the timer
gives 300 to 570 samples a second there). On mote-perf a perf sample
costs about 6 µs (2.6 % over 8646 samples of 2.1 s): the counter's
overflow, a signal through a VM, the handler and its `gettid`; so 4000 Hz
there is at the 3 % line (+2.6 % best, +3.1 % median), and the default
stays 1000. The linux-aarch64 perf source (the podman machine's VM) was
not timed: the VM has no C compiler for wall.c and runs the image only
through `podman machine ssh`. The Windows lines were taken by hand on the
VM (overhead.sh runs natively only): test/prof/lines.mt with 20 000
rounds, plain and `mote build --prof`, 15 runs each interleaved from
PowerShell (`Diagnostics.Process` with stdout and stderr redirected, a
Stopwatch around each), best and median. A sample there suspends the
thread (docs/windows.md §4.7), about 30 µs through the hypervisor, which
is why Windows's default rate is 500 Hz.
