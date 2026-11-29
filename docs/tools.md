# gyr test, gyr bench, gyr check, gyr fmt — the specification of the tools of task 22

This file is the spec of three commands (task 22, part 1): `gyr test`
(`cmd_test` in `src/driver.c`, with std's `std/test/test.gyr` and
`hal.traits.I2cBus`), `gyr check` (`cmd_check`, and what makes it fast),
and `gyr fmt` (`cmd_fmt` in `src/driver.c` and the source-layout mode of
the printer, `ast_format` in `src/print.c`). The compiler support `gyr
test` rests on is specified where it lives: the built-in `assert` and the
intrinsics `test_case`/`test_verdict` in docs/ir.md §4, the test block,
the trap of `assert` and the trap sites in docs/avr.md §2 and §7. The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

The plan (task 22): "`gyr test` compiles every `#[test]` function in a
project into one test image per target, runs it in the simulator, and
reports pass/fail per function from a one-byte result the test harness
writes to a reserved SRAM address, which the simulator reads; a test may
take a `&mut impl I2cBus` and gets `std.test.MockI2c`, a scripted bus that
records transactions and replays responses. `gyr check` is the front end
through task 8 without codegen; it must be fast enough to run on every
save, which it will be in Phase 1 by construction. `gyr fmt` is the
pretty-printer from task 5 with a fixed style and a `--check` mode for
CI." doc.pdf: "gyr test — Runs #[test] functions: in the simulator for
parts, natively and in parallel for hosts, on hardware with --on-device";
"gyr fmt, gyr check … — Formatter, fast type-check without codegen";
"gyr check ≤ 300 ms"; the driver layout's "tests/sim.gyr runs in `gyr
test` against a mock I2cBus".

## 1. Phase 1's part of doc.pdf's `gyr test`

Parts only, in the simulator. `--on-device` (tests on hardware) is
refused with an error that says it is not in Phase 1 (exit 2): there is
no on-device runner. A host target (`--host`, or `[target] host` of
gyr.toml) runs its tests natively since Phase 4 (§2.8).

## 2. `gyr test`

    gyr test [PATH…] [--target NAME | --host NAME] [--until TIME] [--check-roots] [--std DIR]

### 2.1 What it runs

- A **directory** runs every *test directory* at or below it: a directory
  named `tests` that holds `.gyr` files, found in path order, at most
  `TEST_MAX_DEPTH` = 16 levels down and `TEST_MAX_ROOTS` = 64 of them
  (each limit is an error naming it). The `.gyr` files of one test
  directory are the root module of one program, so one image: doc.pdf's
  `drivers/sht40/tests/sim.gyr` is one, and so are the standard library's
  own, `std/<module>/tests/` (`std/bytes/tests`, `std/crc16/tests`,
  `std/fmt/tests`, `std/test/tests`, `std/drivers/sht40/tests`, and
  `std/collections/tests`, the built-in `Pool`'s, docs/bytes.md §5.2,
  and `std/collections/{ring,bitset,vec,heap,map}/tests`, the
  containers', docs/collections.md §9;
  `std/net/tests`, the TCP/IP stack's on the RP2350, docs/net.md §10). A
  directory with no test directory is an error. With no PATH, it is the current directory.
- **Files** given are together the root module of one more image (the
  golden cases of `test/testing/` are single files).

Every function of the root module marked `#[test]` is a test, at most
`TEST_MAX` = 250 per image (the selected test is a byte). A test is
- `fn NAME()`: no parameters, no result; or
- `fn NAME<B: I2cBus>(bus: &mut B)` with the attribute `#[test(i2c =
  SCRIPT)]`: the test takes the bus it talks to, and the harness passes a
  `std.test.MockI2c` that replays `SCRIPT` (§2.5).

Anything else is an error at the function, before anything is built: an
`async` test (a test is a plain fn, which calls async code with
`.block()`), one that returns a value (a test fails by `assert` or a
trap), other parameters, a generic without the bus, a bus test without
`i2c = SCRIPT`, an argument on a test without a bus, `#[test]` on
something that is not a fn. The plan's `&mut impl I2cBus` is written with
a generic, since Phase 1 has no `impl` (a reserved word; static dispatch
through a bound, docs/bytes.md §6.1): it is the same instance per type.

The target is `--target`, else `[target] device` of gyr.toml, else the
ATtiny85, the CLI's default part (as `gyr sim`). The image is one for
the simulator (`--sim`, docs/avr.md §3), behind no bootloader whatever
`[flash] programmer` says.

### 2.2 The image: the harness and the test block

`gyr test` adds one file to the root module before it is resolved, the
**harness**, shown in diagnostics as `(gyr test harness)`; for tests
`adds` and `reads` (the second with `#[test(i2c = READ)]`):

```
// gyr test's harness (docs/tools.md §2.2)
use std.test as gyr_test__

fn main() {
    match gyr_test__.begin() {
        0 => adds(),
        1 => {
            var bus__ = gyr_test__.mock_i2c(READ)
            reads(&mut bus__)
            gyr_test__.finish(&bus__)
        },
        _ => {},
    }
    gyr_test__.pass()
}
```

So a test directory declares no `fn main` (it would be a duplicate). The
program is checked and built like any other (`program.test_image` set),
and the image keeps the **test block** (docs/avr.md §2): two bytes below
the manifest's reserved bytes (`DEVICE.reserved`, docs/manifest.md §4),
which the stack and the statics never reach because the image's
`reserved` counts them: on the ATtiny85 (RAMEND `0x025F`, 2 reserved
bytes for the trap word)

| address | what |
|---|---|
| `0x025E`–`0x025F` | the trap word (docs/avr.md §7) |
| `0x025D` | the **verdict**, `RAMEND − DEVICE.reserved` |
| `0x025C` | the **selected test**, one below |

std.test's built-ins reach them (docs/ir.md §4): `test_case()` reads the
selected test, `test_verdict(v)` writes the verdict. The verdict byte:

| value | meaning |
|---|---|
| `0x00` | the test never started (the run never reached `begin()`) |
| `0x01` `RUNNING` | `begin()` ran: the test started and has not returned |
| `0x02` `PASSED` | `pass()` ran: the test returned |
| `0x40 \| n` `LEFT_OVER` | MockI2c: the test returned after `n` transactions, with steps of the script left |
| `0x80 \| n` `MISMATCH` | MockI2c: transaction `n` (from 0) is not the script's next step |

### 2.3 A run, and `assert`

Each test is a run of its own, from power-on: the simulator is made from
the manifest (docs/sim.md §2), the image loaded, the selected test written
to its byte (the startup clears `.bss` and copies `.data`, and leaves the
test block alone), and the core run until one of
- `break`: `main` returned (docs/avr.md §3);
- a **watchdog reset**: the test trapped. The trap handler writes the
  trap word and starts the watchdog (docs/avr.md §7); the run stops at
  the reset, so the test runs once;
- the **cycle limit**: 1 s of the part's clock (1 000 000 cycles at the
  factory 1 MHz), or `--until TIME` (docs/sim.md §7). A test that loops
  forever gets a verdict too;
- a simulator error (docs/sim.md §6), which is also reported as one.

A trap or a hang in one test does not touch the others: every test of
the image gets a verdict.

**`assert(c)`** is a built-in (doc.pdf mentions "an assert on a slice
length"): `c` is a `bool`, the call is a statement of type `()`, and a
false `c` traps with the IR reason `assert` at the call (docs/ir.md §4).
It is not test-only: in a program it is a trap like any other. Under
`comptime` a false `c` is an error at the assert ("assertion failed").

### 2.4 Verdicts and the report

After the run: a `break` with the verdict `PASSED` and no reset is a
pass. Otherwise the test failed, and why, in this order:

1. a verdict of `0x40` or more: the MockI2c's message (§2.5);
2. a reset: the trap word's word address is looked up in the image's
   trap sites (docs/avr.md §7): `assertion failed at FILE:LINE:COL` for
   an `assert`, `trap REASON at FILE:LINE:COL` for any other check (an
   overflow in the code under test names that code's line); a word with
   no site says `trap REASON at 0xADDR`;
3. the cycle limit: `no verdict in N cycles (T ms): a hang, or give it
   more with --until`;
4. a simulator error, or a `break` without `PASSED`.

The report goes to stdout, one block per image:

```
test      std/crc16/tests (attiny85, 5 tests, 1071 bytes of flash)
ok        ccitt_false_check_value      510 cycles
FAIL      xmodem_check_value           assertion failed at std/crc16/tests/crc16.gyr:16:5
result    4 passed, 1 failed
```

`ok` lines give the executed cycles of the run (startup included). Each
failure is also an error at its most precise place: the `assert` or the
check (`assertion failed in test NAME`, `trap overflow in test NAME`), or
the test's name (`test NAME: …`); in a build with guards, a guard hit is
`guard trap: KIND in 'REGION' (row N) at ADDR` at the test's name
(docs/security.md §6, `test/security/test_guard.gyr`). A root without tests says `no #[test]
functions`. Exit 0 when every test passed, 1 when one failed or the
program had errors, 2 for a bad command line or an unreadable input.

### 2.5 `std.test.MockI2c` and `hal.traits.I2cBus`

`hal.traits.I2cBus` (doc.pdf: "Hardware buses via traits: SpiBus,
I2cBus, UartTx / UartRx … one async trait on every tier"; the SHT40
driver "requires only hal.I2cBus"):

```
pub enum I2cError { Nack }

pub trait I2cBus {
    async fn write(&mut self, addr: u8, data: &[u8]) -> Result<(), I2cError>
    async fn read(&mut self, addr: u8, buf: &mut [u8]) -> Result<(), I2cError>
    async fn write_read(&mut self, addr: u8, data: &[u8], buf: &mut [u8]) -> Result<(), I2cError>
}
```

`addr` is the 7-bit address, not shifted. `Nack` is the device not
acknowledging its address or a byte written. `write_read` is a write and
a read with a repeated start between them. A Tier 0 bus completes each
transaction before its first poll returns, so `.block()` is the plain
call (docs/async.md §10).

`MockI2c<n>` (doc.pdf: "a scripted bus that records transactions and
replays responses") implements it from a script, a `[u8; n]` of steps:

| step | bytes | the test must |
|---|---|---|
| `test.W` | `W, addr, k, b1 … bk` | write exactly these `k` bytes to `addr` |
| `test.R` | `R, addr, k, b1 … bk` | read `k` bytes from `addr`; it gets `b1 … bk` |
| `test.NACK` | `NACK, addr` | make its next transaction to `addr`; that one gets `Err(I2cError.Nack)` |

`write_read` is a `W` step and an `R` step. A transaction that is not the
next step (another kind, address, length or written byte, or past the
end) sets the verdict `MISMATCH | n` and traps, which stops the test; the
harness's `finish(&bus)` after the test sets `LEFT_OVER | n` and traps
when steps are left. The mock **records** what the test did, in the
script's encoding, in `log` (as much as fits `n` bytes), with
`at.logged` bytes and `at.count` transactions, which a test can read. Only
the four methods are instances of `n`; the work is done on slices
(`put_write`, `get_read`), once per image.

How a test gets one: from the harness, which makes it from the script
its attribute names (`var bus = mock_i2c(SCRIPT)`, the constant's length
is `n`, docs/bytes.md §6.2) and passes `&mut bus`. A test without a bus
may make one itself (`test.mock_i2c(SCRIPT)`) and call `test.finish`.

### 2.6 Where it runs

`./test/run.sh` runs `gyr test std` as one of its suites
(`gyr_test:std`), so every CI job that runs the suite runs the standard
library's tests, the SHT40 driver's among them
(`std/drivers/sht40/tests`, docs/drivers.md §3). Golden cases of the command are in `test/testing/`
(their first line is `// gyr: test …`).

**On a Cortex-M part** (`--target rp2040`, or a test directory's
gyr.toml naming one): the image is the Thumb backend's for the simulator
(docs/thumb.md §7: the verdict at `stacks[0] − 12`, the selected test at
`− 16`), each test a run of the Cortex-M simulator from power-on (the
machine of the manifest, docs/sim_rp2.md §2) until the `bkpt` of a
returning main, the SYSRESETREQ a trap makes, or the limit (1 s of the
part's clock). A trap is found by the trap word's halfword offset of the
faulting `bl` from the image's start, modulo 4096 (docs/thumb.md §7).
`./test/run.sh` runs `gyr test std --target rp2040`
(`gyr_test:std_rp2040`): every test of the standard library on the
RP2040 (bytes, collections, crc16, fmt, test, the drivers, and the HAL's
own: `std/hal/{gpio,timer,uart,pcint,power}/tests/`, whose gyr.toml
names the RP2040, so plain `gyr test std` runs them there too).

### 2.6.1 Core blocks

A test image is one program, core 0's: the harness is its main. A test
file with a core block is refused (`gyr test runs one program, core 0's:
a test file has no core block …`, docs/cores.md §9;
test/testing/err_core.gyr); a core's functions are tested from `#[test]`
fns. `std/sync/tests` runs the ring Spsc, the shared Channel and the
shared Watch on one core. This stays so (task 36 decided it with the
executor per core in hand): a test runs a function to its verdict and the
harness reads one verdict word from core 0's reserved words, so a second
program running beside it could only make the verdict depend on how the
two cores interleave; what two cores do together is tested by golden
simulator cases with their scripts (test/cores/), which see both cores'
pins, their sleep and their reports.

### 2.7 Limits

`TEST_MAX` = 250 tests per image, `TEST_MAX_ROOTS` = 64 test directories
per run, `TEST_MAX_DEPTH` = 16 directories below a PATH. A trap is found
by its word address modulo 4096 words (docs/avr.md §7): on a part above
8 KiB two trap calls 8 KiB apart would be one; the first is named.

### 2.8 On a host

`gyr test PATH --host NAME`, or a test directory or project whose
gyr.toml says `[target] host = "NAME"` (Phase 4, tasks 79 and 81;
`test_host` in `src/driver.c`): the root is found, checked and given
the same harness (§2.2) as for a part, and built by the host's backend
as a **test image** (`HOST_OPT_TEST`, src/a64_rt.c, src/x64_rt.c) for
the AArch64 hosts and linux-x86_64 (its trap line's offset is the call's:
the return address less 5, docs/x64.md §6.3).

The test block is two bytes of the image's `.bss`: `_start` reads the
selected test from `argv[1]` (decimal) into the selected-test byte, and
the process's exit status is the verdict byte (§2.2's values) when main
returns. The image is written once into a fresh directory under
`$TMPDIR` (removed afterwards), and each test is a **process of its
own**, `IMAGE K`: natively when the host is the machine gyr runs on,
else through the container command of docs/host.md §10 (`[run]
container`, else `GYR_CONTAINER`), with `K` as its one argument; with
neither, it is an error that says so. The process's stdout and stderr
are read line by line, however much it prints, and not shown: only
lines that start `gyr: ` mean anything (the first 512 bytes of a line
are kept, `TEST_HOST_LINE_MAX`).

A trap in a test image writes, after the trap's own `gyr: trap:
REASON` line, its **test line** to stderr:

    gyr: test trap VV OOOOOOOOOOOOOOOO

the verdict byte `VV` (a MockI2c's verdict is set before it traps, §2.5)
and the offset of the trap's `bl` from the start of `.text`, both in hex
(the offset, not the address: the loader may move the image). The image
records every call of its trap with the IR's reason and place
(`a64_image.traps`), so the offset names the line as the simulator's trap
word does (§2.4), without its modulo.

A test image with data stacks writes, when main returns, its **stacks
line**, `gyr: stacks HHHHHHHHHHHHHHHH …`, each stack's resident bytes in
hex (task 73, docs/host.md §13.1): gyr test keeps the most of each stack
over the root's tests and writes them to `.gyr/stacks/last.txt` in the
project's directory, which `gyr size --stacks --host` prints as each
stack's measured high-water mark. The line changes no verdict.

The verdicts, in §2.4's order: a test passes when its process exits with
status 2 (`PASSED`) and printed no test line; else a test line's verdict
of `0x40` or more is the MockI2c's message; a test line with a known
offset is `assertion failed at FILE:LINE:COL` or `trap REASON at
FILE:LINE:COL` (an error at that place, `… in test NAME`), with an
unknown one `trap REASON`; a root check's or a guard page's `gyr: trap:`
line without a test line (`--check-roots` builds, task 72) is `trap
WHY`; then the time limit; a process that could not start; a signal
(`it ended with signal N (NAME)`); any other exit `it stopped without a
verdict (exit status N)`.

What is the simulator's has a host's equivalent or is refused:

- **the cycle limit**: `--until TIME` is each test's **wall-clock**
  limit on a host (ns, us, ms, s or min; default 10 s,
  `TEST_HOST_LIMIT_MS`); cycles are refused. At the limit the process
  group gets SIGTERM, then after 5 s SIGKILL (a container's client passes
  the SIGTERM on to the image when the image runs under an init:
  `podman run --init`, docs/host.md §10), and the test fails with `no
  verdict in N ms: a hang, or give it more with --until`;
- **the write hook**: there is no simulator to watch stores. Its host
  replacement is `--check-roots` (task 72), which gyr test passes to
  the build; a failed root check or a guard-page hit is the test's trap;
- **cycles**: an `ok` line gives no number (a wall-clock time is not
  reproducible), and the header gives the image's bytes:

```
test      verdicts.gyr (macos-aarch64, 9 tests, 33264 bytes of image)
ok        adds
FAIL      asserts        assertion failed at verdicts.gyr:25:5
```

The goldens of the host runner are `test/testing/host/` (every verdict
of §2.4, a pool link test, and a project whose gyr.toml names the host),
run by `test/testing/host/run.sh` against `CASE.HOST.expected`: golden
cases cannot skip by platform, so they are golden `gyr check` cases and
the runs a script step, skipped with a line for a host that can run
neither natively nor in `GYR_CONTAINER`. `test/host_corpus.sh` runs
`gyr test` on every test directory of std/ on both AArch64 hosts
(docs/host.md §12).

### 2.9 `gyr bench`

    gyr bench [PATH…] [--host NAME] [--runs N] [--diff] [--json] [--until TIME] [--std DIR]

Phase 4 task 71 (`cmd_bench` in `src/driver.c`, the bench image in
`src/a64_rt.c`): "`#[bench]` functions run under the cycle counter
(`cntvct_el0` on AArch64, `rdtsc` on x86-64) with the median and spread
over `[bench] runs`, a refusal to print silently when spread exceeds
tolerance, `--diff` against the last run, `--json` for CI".

**What it runs.** As `gyr test` (§2.1), with `benches` for `tests`: a
directory runs every *bench directory* (one named `benches` that holds
`.gyr` files) at or below it, each the root module of one image
(`BENCH_MAX_ROOTS` = 64, the same depth limit); files given are together
the root of one more. Every fn of the root module marked `#[bench]` is a
bench, at most `BENCH_MAX` = 250 an image: `fn NAME()`, no parameters, no
result, not async, not generic, with no argument on the attribute (each
refusal an error at the fn, as §2.1's). A root with `#[bench]` functions
declares no `fn main`: gyr bench adds its own, the harness of §2.2
(shown as `(gyr bench harness)`), the bench selected by `argv[1]`. A
root with no `#[bench]` fn but a `fn main` is **benched whole**: `main`
is its one bench, named `main`, and the image is the program itself (so
a program `gyr run` runs is benched as it is: `bench/goose/*.gyr`). A
root with neither is an error.

**Only on a host.** The counter is the host's: `--host NAME`, else
`[target] host` of gyr.toml. Without a host it is an error ("bench:
#[bench] runs on a host's cycle counter; NAME is a part: gyr timing and
gyr sim --profile count a part's cycles"), and `#[bench]` on a fn of a
program built for a part is an error at the attribute in every command
(`gyr check` too): "#[bench] needs a host's cycle counter (docs/tools.md
§2.9); on a part, gyr timing and gyr sim --profile count cycles". The
AArch64 hosts read `cntvct_el0` (an `isb` before each read) and its
frequency `cntfrq_el0` (24 MHz on Apple silicon); the x86-64 backend
reads `clock_gettime(CLOCK_MONOTONIC)`, its ticks nanoseconds and its
frequency 10^9 (rdtsc's rate is not known to the program, docs/x64.md
§6.3).

**The bench image** (`HOST_OPT_BENCH`, with `HOST_OPT_TEST` for a
harness): `_start` reads the counter just before its call of `main` and
again when `main` returns, and writes to stderr, before the process ends,

    gyr: bench TTTTTTTTTTTTTTTT FFFFFFFFFFFFFFFF

the ticks between the two reads and the counter's frequency, in hex. What
is timed is `main`: for a harness the selection and the bench, for a
program benched whole all of it but `_start`'s mapping of the data
stacks. A trap writes its lines as a test image's do (§2.8) and no bench
line.

**Runs.** The image is written once into a fresh directory under
`$TMPDIR` (removed afterwards), and each run is a process, `IMAGE K`,
natively or through the container command, as §2.8's tests. Each bench
runs once as a **warm-up**, not counted (a fresh image is paged in, and on
macOS checked, on its first runs), then `[bench] runs` times (gyr.toml,
default 5; `--runs N` overrides it; at most `BENCH_RUNS_MAX` = 100). A
run counts when its process wrote its bench line and, for a harness,
exited with status 2 (`PASSED`); else the bench fails with §2.8's words
(`trap REASON at FILE:LINE:COL`, `it ended with signal N (NAME)`, `no
bench line in N ms: …`), an error at its fn, and its other runs are not
made. `--until TIME` is each run's wall-clock limit (default 60 s,
`BENCH_HOST_LIMIT_MS`). The process's output is read line by line and
only its `gyr: ` lines are kept.

**The numbers.** Over a bench's runs: the **median** of their ticks (of an
even count, the mean of the two middle ones, rounded down), in ns
(ticks × 10⁹ / frequency, rounded down), and the **spread**, (max − min)
/ median, in tenths of a percent. A bench is `ok` when its spread is at
most `[bench] tolerance` (percent, default 5; `tolerance = 5` or `"5%"`),
else `NOISY`: its row is printed with the spread and the tolerance, and
it is an error, "bench NAME: the spread of its N runs is S %, over
[bench] tolerance T %: its median is no result (quiet the machine, or
raise runs or tolerance)". A noisy bench makes the command exit 1: a
number that is mostly noise is never printed as if it were a result.

```
bench     timing.gyr (macos-aarch64, 2 benches, 5 runs, 33360 bytes of image, counter 24000000 Hz)
ok        adds    1.250 ms  30000 ticks  spread 2.0 %
NOISY     loops   2.500 ms  60000 ticks  spread 8.3 %, over the tolerance of 5 %
result    1 ok, 1 noisy, 0 failed
```

A time is printed in the unit that gives it at least one digit before the
point (ns, us, ms, s), with three decimals (none for ns).

**`--diff`** compares each bench with **the last run**: the file
`.gyr/bench/last.txt` in the project's directory (that of gyr.toml,
else the current directory), written after every run of gyr bench in
which no bench failed or was noisy, one line per bench, `ROOT NAME
MEDIAN_NS TICKS` (tab-separated; a run replaces the lines of the roots it
ran and keeps the others). With `--diff` each `ok` row ends with the
change, `+3.1 % slower` or `-2.0 % faster` against the last median, or
`same` when the change is within the tolerance, or `new` for a bench the
file has no line for. The change is information: it does not change the
exit status.

**`--json`** prints one JSON object on stdout in place of the text (the
diagnostics stay on stderr):

```
{"host":"macos-aarch64","runs":5,"tolerance_pct":5,"roots":[{"root":"timing.gyr",
 "image_bytes":33360,"counter_hz":24000000,"benches":[{"name":"adds","status":"ok",
 "median_ns":1250000,"median_ticks":30000,"min_ticks":29800,"max_ticks":30400,
 "spread_permille":20,"ticks":[30000,29800,30400,30000,30100],"last_ns":null}]}]}
```

`status` is `ok`, `noisy` or `failed` (with `"why"`); `last_ns` is the
last run's median with `--diff` and a line for it, else `null`.

**A fake counter for the goldens.** With `GYR_BENCH_FAKE=T1,T2,…`
(decimal ticks) in the environment, every counted run's ticks are the
list's next value instead of the image's, in order across the whole
command and from the start again when it ends, and the frequency is
24 000 000 Hz. The image is still built and every run still made and
checked, so only the numbers are made up. `test/bench/run.sh` runs
`test/bench/`'s cases this way on each AArch64 host that can run here
(skipping with a line otherwise), in a copy of the directory under
`$TMPDIR` so that `.gyr/bench/` lands there, against
`CASE.HOST.expected`: the text, the noisy refusal, `--diff` before and
after a last run, `--json`, a program benched whole, and the failures.
The refusals that need no run are golden `gyr check` and `gyr bench`
cases of `test/bench/` (`err_*.gyr`).

## 3. `gyr check`

`gyr check` runs the front end (`front_end` in `src/driver.c`): it loads
the program and the modules it uses, resolves names, type-checks
(`types_check`), infers roots (`roots_check`, task 8), runs the comptime
interpreter (task 9, which writes `gyr.lock`) and checks the program
against the device manifest (task 10) and its call graph (`calls_check`,
docs/calls.md), each stage only when the one before reported nothing. It
lowers nothing: no IR (docs/ir.md), no pass, no backend, no image. So it
is the plan's "front end through task 8 without codegen", with the
checks of tasks 9 and 10 that are also front-end errors (a constant that
does not evaluate, a register written that the manifest says is
read-only): an editor running it on every save sees every error `gyr
build` would report before code generation. `gyr lsp` runs the same front
end on the editor's buffers after every change (docs/lsp.md §4).

**Speed.** `bench/check.sh` measures it, the median of 5 batches of 10
runs (`time -p`, so 1 ms per run of resolution), on the hardware
acceptance program (`test/hw/attiny85/accept`) and, for each part with a
manifest, on a program that uses every module of `std/` (an upper bound
for what any program of the tree loads), and fails above 300 ms (doc.pdf:
"gyr check ≤ 300 ms"; `LIMIT_MS`). The CI job `check-speed` runs it;
`UPDATE=1 bench/check.sh` writes the numbers to `bench/check.txt`; a
program that does not check, or a row without a time, fails it too (a
module that names one part's registers must `use hal.devices.PART`, so
the program of another part leaves it out; a module that names a
capability, `pub const REQUIRES: Str = "dma"` (docs/dma.md §7), is left
out of a part whose CAPS lacks it). They are tens of milliseconds at most
(55 for the RP2040's, which loads the PIO engine, the cpu engine and DMA):
programs are small and every stage is linear in them, which is the
plan's "by construction".

## 4. `gyr fmt`

    gyr fmt PATH… [--check]
    gyr fmt FILE -o -

formats each file given, and every `.gyr` file under each directory given
(path order, at most `FMT_MAX_DEPTH` = 16 levels, dot files skipped), in
place. `--check` changes nothing: it prints the path of each file that is
not formatted on stdout, says how many on stderr, and exits 1 when there
is one. `-o -` prints the one file given, formatted, on stdout (the
golden cases of `test/format/`). A file with a syntax error is reported
and left alone (exit 1).

### 4.1 The style

`gyr fmt` is the printer of task 5 (`src/print.c`, the round trip of
`gyr parse`) in a mode that takes the source's layout (`ast_format`).
The canonical printer decides every line break itself; the formatter
keeps the author's, so formatting a file the tree already writes this way
changes nothing, and lines do not move (the golden suite's line numbers
and `// error@` annotations stay right). Its one style:

- **Indentation**: four spaces per level: a block, a brace list, and the
  continuation of a broken list or expression. No tabs.
- **Spacing inside a line**: the printer's: one space around binary
  operators, `=`, `=>` and `->`, after `,` and `:`, inside `{ a, b }`
  and `{ stmt }`, none inside `( )`, `[ ]`, `< >` and `.{ }`; parentheses
  are kept as written; literals are printed from their source text.
- **Line breaks** are the source's, where the grammar has a list or an
  operator: every element of a delimited list (statements, items, fields,
  variants, arms, arguments, parameters, array and tuple elements, struct
  literal fields, use groups, generic arguments) starts a line exactly
  when it does in the source, one level in; a closer on a line of its own
  stays there, at the opener's level, and the element before it gets a
  comma. A break after a binary operator, `=` (a binding or an
  assignment), `=>` and before `->` is kept, one level in. A block on one
  line stays on one line; statements on one line stay there, separated by
  `; `, and a `;` that ends a line goes. Nothing else breaks, and nothing
  is reflowed: no line limit.
- **Commas**: between the elements of a list; after the last only when
  its closer is on a line of its own, or in a one-element tuple. An arm
  whose body is a block ends its line without a comma.
- **Blank lines**: one where the source has one or more, between items,
  statements, fields or arms and around comments; none at the top of a
  file, right after an opening delimiter or right before a closer.
- **Comments** are kept, each after the same code as before: a comment
  on a line of its own stays on its own line, at the indentation of what
  follows it (or of the list's elements, before a closer); a comment
  after code stays after it on that line, at its source column when the
  code ends before that column (comments aligned by hand stay aligned),
  else one space after the code. Trailing white space is removed.
- **Kept as written**: a range of bit fields (`pb0..pb5: 1`, which the
  parser expands, docs/manifest.md §2), the body of `program`, `shader`
  and `core` items, string and number literals.
- A file ends with one newline.

**Comments with no place.** A comment inside an expression where the
grammar has no list and no operator break (after a `.` that continues a
line) cannot be put back: `gyr fmt` reports it at the comment and leaves
the file as it is, rather than drop it.

### 4.2 What it checks before it writes

Each formatted text is parsed again and must give the same tree
(`ast_dump`, spans not compared), every comment must follow the same
token (commas and semicolons not counted), and formatting the text again must change
nothing. A failure is a bug of the formatter, like a failed IR verifier:
`gyr: internal error: fmt: …` and an abort, before anything is written.
`test/fuzz_lex.sh` with `CMD=fmt ARGS="-o -"` feeds it mutated files
under the sanitizers (a CI fuzz job).

### 4.3 The tree

`test/fmt.sh` runs `gyr fmt --check` over every `.gyr` file under
`std/`, `bench/`, `test/`, `examples/` and `drivers/` (those that exist),
and `FIX=1 test/fmt.sh` formats them; the CI job `fmt` runs it. One rule
leaves files out, not a list: a golden case whose directive runs the
lexer, the parser or the formatter (first line `// gyr: lex`, `// gyr:
parse` or `// gyr: fmt`) is input text for the tool it tests, oddly laid
out or broken on purpose.

Formatting the tree when `gyr fmt` came in changed 13 of its files (the
golden suite passed unchanged, no line moved): the continuation lines of
the `wake_on` lists of five device manifests (aligned under their `[`,
now one level in), `q<8,8>` written without its space in seven test
programs, and the hand-aligned `=>` of one select (`test/exec/conc.gyr`).

### 4.4 Tests

`test/format/`: `layout.gyr` (every rule of §4.1 on a file laid out badly
on purpose; its golden is the formatted text), `check.gyr` and `clean.gyr`
(`--check` on an unformatted and a formatted file), `lost.gyr` (a comment
with no place), `err_syntax.gyr`, `err_output.gyr`; the whole tree through
`test/fmt.sh`.
