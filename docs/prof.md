# mote prof — the specification of the sampling profiler (Phase 4, task 84)

This file is the spec of `mote prof` and `mote build --prof` (`cmd_prof`,
`prof_config` and `build_host` in `src/driver.c`, which build and run the
image; `src/prof.c` with `src/prof.h`, which read the samples, attribute
them and print the table), of the profiling image's runtime
(`HOST_OPT_PROF`: `src/a64_prof.c` for the AArch64 hosts, `src/x64_prof.c`
for the x86-64 hosts with Windows's timer thread in `src/x64_win.c`
(§2.5, docs/windows.md §4.7), called from `_start`, `__mote_exit`, `__mote_trap` and
`__mote_thread_entry` in `src/a64_rt.c`, `src/x64_rt.c` and
`src/x64_threads.c`) and of the task pointer the async lowering stores
for it (`src/async.c`, §5). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

The plan (task 84): "A sampling profiler with two sources behind one
tool: perf_event_open on Linux (cycle-counter sampling of the instruction
pointer), and on macOS a SIGPROF timer with a signal handler that records
the interrupted pc and the executor's current task (the kernel's own
counters are not reachable without entitlements, and a timer at 1–4 kHz
is enough for a profile). Samples are attributed to functions through the
DWARF line tables from Phase 2's task 45, to tasks by recognising the
executor's poll frames and reading the task's state tag from its struct,
and to threads by tid. Output is a sorted table and, with --flame, a
folded-stack file for any flame-graph renderer. … Done: a known-hot
program (the line counter) shows > 95 % of samples in count_newlines on
both sources; the HTTP server shows time split across serve instances and
the wait call; the profiler's own overhead under 3 %, measured."

**Decisions** (made without the plan's authors; each is a section below):

- *In-process sampling on both sources* (§2). The image samples itself:
  an external sampler cannot read another process's registers on macOS
  without entitlements, and on Linux the image runs in containers and VMs
  where mote is not. One signal handler records one kind of sample for
  both sources; they differ only in what raises SIGPROF: `setitimer` for
  the timer, a perf counter's overflow delivered as a signal for perf.
- *No perf ring buffer* (§2.3). Its records would give the pc and tid, but
  not the executor's current task, which only code in the process can
  read at the moment of the sample. The signal is also what the plan asks
  of macOS, so both sources share the handler.
- *"Recognising the executor's poll frames" is a store, not a frame
  walk* (§5): the executor's polls are inlined into its loop (`exec.full.run`
  holds them all in a typical build), so no poll frame is left to
  recognise. The async lowering stores the polled instance's state address
  into one static around each poll; the handler reads it and the state's
  tag. Frames are still walked, for the call stacks.
- *Source functions through the line table* (§4 rule 4): the image's line
  rows (the ones the DWARF line programs are written from) map each place
  to a source position, and the program's syntax trees map the position to
  the `fn` that holds it. So inlined code is credited to the function it
  was written in.
- *The samples are written when the run ends* (§3), as text on stderr,
  which crosses every container command; `--until` ends a server's run
  with SIGTERM, which the image takes as its end.

## 1. The command

    mote prof FILE.mt|DIR [--host NAME] [--source timer|perf] [--event cycles|cpu-clock]
              [--rate HZ] [--until TIME] [--flame] [-o FILE] [--raw] [--samples FILE]
              [-v] [--std DIR] [-- ARGS…]

A host program only (`--host NAME`, else `[target] host` of mote.toml);
a part is refused: "prof: NAME is a part: mote sim --profile times every
call of a part's program (docs/stack.md)". mote prof builds the program
as a **profiling image** (§2), runs it once (natively when the host is
this machine, else through the container command of docs/host.md §10, as
`mote run` does, with ARGS after `--`), reads the samples the image
writes when it ends (§3), and prints the table (§4).

- `--source`: `timer` (§2.2) or `perf` (§2.3). The default is the host's
  best: `timer` on macOS, `perf` on Linux. `perf` on macOS is refused
  ("the perf source is Linux's perf_event_open; macos-aarch64 has the
  timer source").
- `--event` (perf only): `cycles`, the CPU's cycle counter
  (`PERF_COUNT_HW_CPU_CYCLES`), or `cpu-clock`, the kernel's software
  clock (`PERF_COUNT_SW_CPU_CLOCK`). Without it the image tries `cycles`
  and falls back to `cpu-clock` when the machine has no counter to give
  (a VM without a virtual PMU, §8).
- `--rate HZ`: samples a second of CPU time, 100 to 4000 (default 1000).
  It is what the image asks for; the kernel may give fewer (§8), and the
  header says what came.
- `--until TIME`: a wall-clock limit (as `mote run --until`, docs/host.md
  §10): at the limit the process group gets SIGTERM, which a profiling
  image takes as the end of the run (§3); 5 s later SIGKILL. A server is
  profiled this way. Without it the run lasts until the program ends.
- `--flame`: the folded stacks (§4.2) on stdout in place of the table;
  with `-o FILE` they go to FILE and the table to stdout.
- `--raw`: the image's sample lines (§3) on stdout, unattributed, as they
  came; such a file is what `--samples` reads.
- `--samples FILE`: no run: the samples are FILE's lines (§6), attributed
  against the image just built (built as the run would build it: the same
  options give the same image). The goldens use it.
- `--gpu`: the GPU's profile instead of the sampler's: the frames'
  timestamp queries std.gpu writes, the frame rate and each stage's GPU
  time, `-o` the frame log (docs/gpu.md §7); with `--samples` the frame
  lines come from the file. The timestamps are the engine's: Vulkan's
  timestamp queries, Metal's counter sample buffers at the encoders'
  stage boundaries (docs/gpu.md §10.6); the report is the same.
- `-v`: every row of every section (otherwise the first `PROF_TOP` = 25,
  then one line for the rest).

The program's stdout and the lines of its stderr that are not the
profiler's go to mote's stderr, so that stdout holds the table (or the
folded stacks) alone; its stdin is mote's. mote prof exits 0 when the
program ended with status 0 or was stopped at `--until`; else 1 with an
error that says how it ended ("the program trapped: WHY" after a trap's
line, a status, a signal), after the table of what was sampled; 1 when the source was refused (§2.3) or the run wrote
no samples; 2 for a bad command line.

`--raw`, `--samples` and `--flame` are the text dumps of the pass
(AGENTS.md: every pass dumps text): the raw lines are the sampler's
output, the table and the folded stacks the attribution's.

### 1.1 `mote build --prof`

`mote build --host NAME --prof [--source S] [--event E] [--rate HZ] FILE
[-o OUT]` writes the profiling image itself (refused for a part and with
`--lib`). Run anywhere, it writes §3's lines to its stderr when it ends;
`mote prof --samples THAT_STDERR FILE` with the same options attributes
them. `test/prof/overhead.sh` times such an image against the plain one.

## 2. The profiling image

`HOST_OPT_PROF` (a64.h) builds the program as `mote build` would, with
the async lowering's task pointer (§5) and a runtime the backend emits on
demand as helpers (`A64H_PROF_*`, `X64H_PROF_*`):

- `__mote_prof_start`, called by `_start` after the signal handlers and
  before `main`: maps the sample buffer (§2.1), installs
  `__mote_prof_sig` as SIGPROF's handler (`SA_SIGINFO | SA_ONSTACK |
  SA_RESTART`, with `__mote_sigreturn` as the restorer on Linux), installs
  `__mote_prof_term` as SIGTERM's handler when the program binds no
  `#[isr(SIGTERM)]` (one that does ends its own way, through `__mote_exit`
  or main's return), and arms the source (§2.2, §2.3). A profiling image
  always installs the alternate signal stack and guard handler of
  docs/host.md §13.2 (main's thread has one even without data stacks or
  threads; every worker has one, docs/threads.md §7), and SIGPROF's
  handler runs on it, so a sample costs no stack the bounds of
  docs/host.md §13.2 and docs/threads.md §7 did not count. `SA_RESTART`
  restarts what can be restarted; std.os goes round again on `EINTR`
  where a call is not restarted (docs/os.md).
- `__mote_prof_sig`, the handler (§2.4).
- `__mote_prof_dump`, which stops sampling and writes the samples (§3):
  called by `_start` when `main` returns, by `__mote_exit` (the IR's
  `exit`, so an async program's end too, docs/host.md §9.1), by
  `__mote_trap` after its lines, and by `__mote_prof_term`, which then
  ends the process with status 143 (128 + SIGTERM).
- `__mote_prof_thread`, called by `__mote_thread_entry` on each new
  thread before its entry: lets SIGPROF through on the thread (a worker
  starts with every asynchronous signal blocked, docs/threads.md §7) and,
  for the perf source, opens the thread's own counter with the event
  main's thread got (a refusal leaves the thread unsampled).
- `__mote_prof_put` and `__mote_prof_text`, the dump's hex numbers and
  text into its buffer.

`mote test`, `mote bench` and `--lib` images are never profiling images;
`--check-roots` and data stacks combine with one. A program that binds
`#[isr(SIGPROF)]` is refused when its image is built: "prof: the program
handles SIGPROF (an #[isr(SIGPROF)] fn), the signal the profiler samples
with (docs/prof.md §2)".

### 2.1 The sample buffer

`PROF_SAMPLES` = 262 144 records of `PROF_RECORD` = 256 bytes (64 MiB),
mapped `MAP_NORESERVE` so that only the records written become resident.
The control block, 64 bytes of `.bss`: +0 the buffer, +8 its records, +16
the next record (taken with an atomic add, `ldaxr`/`stlxr` or `lock xadd`,
so threads never share one), +24 the stop flag, +32 main's thread, +40 the
event the source got (§3's EVENT), +48 the dump's flag. A record:

    +0   pc            the interrupted pc
    +8   lr            AArch64: x30; x86-64: the word at the interrupted rsp
    +16  tid           the thread (§2.4)
    +24  task          the task pointer (§5), 0 outside a task
    +32  tag | depth << 8   the task's state tag (its byte at offset 0), the frames
    +40  frames[27]    return addresses up the frame-pointer chain, innermost first

A sample past the last record is lost: the next-record counter still
counts it, and the dump says how many were lost (§3), which mote prof
warns about. At 1000 samples a second the buffer holds 4.4 minutes of one
thread's CPU time. When the buffer cannot be mapped the image writes
`mote: prof refused c` (ENOMEM) and ends with status 125.

### 2.2 The timer source (macOS, and Linux with `--source timer`)

`setitimer(ITIMER_PROF)` at 1/HZ: SIGPROF after each 1/HZ of the
process's CPU time, user and system. On macOS the kernel delivers it to
the thread that was running, which is what attributes it to that thread.
On Linux ITIMER_PROF is a process-wide timer whose signal the kernel
gives to main's thread first, whichever thread spent the time: with
threads, Linux's timer source attributes to the wrong thread, and its
header says so (`ITIMER_PROF (main's thread first)`); it is the fallback
for where perf_event_open is refused (an emulator, a container's seccomp
profile). Linux's ITIMER_PROF ticks with the kernel's `CONFIG_HZ`, so it
gives at most that many samples a second (250 on Debian's kernels). A
timer counts CPU time, so a thread blocked in a system call takes no
samples while it sleeps: a profile is of where the CPU went, not of
wall-clock time.

### 2.3 The perf source (Linux)

`perf_event_open` for the calling thread (`pid` 0, `cpu` −1) with
`freq` = 1, `sample_freq` = HZ and `exclude_hv`, the attribute's first 64
bytes (`PERF_ATTR_SIZE_VER0`), no ring buffer: the counter's overflow is
delivered as a signal, `fcntl(F_SETFL, O_ASYNC)`, `F_SETSIG` SIGPROF and
`F_SETOWN_EX` (`F_OWNER_TID`, the thread's tid), so that the handler of
§2.4 records the same sample as the timer's. Each thread opens its own
counter (`__mote_prof_thread`), so a thread is sampled for its own time
and its signal comes to it. The image tries, in order, until one opens:
`cycles` counting user and kernel time (event 0), `cycles` user only (1,
`exclude_kernel`: a `perf_event_paranoid` of 2 refuses kernel time),
`cpu-clock` with kernel time (2), `cpu-clock` user only (3); `--event`
keeps the two of its event. When none opens, `__mote_prof_start` writes

    mote: prof refused ERRNO

(the last refusal's errno, hex) and the process ends with status 125;
mote prof says "prof: perf_event_open was refused (errno N, NAME): a
container's seccomp profile, an emulator, or kernel.perf_event_paranoid;
--source timer samples with SIGPROF instead (docs/prof.md §2.3)". A
user-only event never samples the kernel's time: a system call's cost is
then not in the profile.

### 2.4 The handler

`__mote_prof_sig(sig, info, ucontext)` touches only the registers a call
may clobber (macOS's `_sigtramp` keeps what it needs in the others):

1. returns at once when the stop flag is set;
2. takes the next record (the atomic add); returns when it is past the
   buffer;
3. reads pc, lr and the frame pointer from the ucontext (Linux AArch64:
   `uc_mcontext` at 176, x29 at 416, x30 at 424, pc at 440; Darwin:
   `uc_mcontext` the pointer at 48, then fp at 248, lr at 256, pc at
   272 of the mcontext; Linux x86-64: `gregs` at 40, rbp at 120, rsp at
   160, rip at 168, and the word at rsp as lr);
4. the thread: Linux's `gettid`; on macOS `tpidrro_el0`, the thread's own
   TSD base, which no other thread has;
5. the task pointer (§5) and, when it is not 0, the byte it points at;
6. the frame-pointer chain from the interrupted frame pointer: a record
   is (saved frame pointer, return address) on both ISAs; the walk takes
   each return address while the frame pointer is non-zero, 8-aligned,
   below 27 frames, and the next one is above it by less than 16 MiB
   (`PROF_FRAME_GAP`). Both backends keep the chain (x29 and rbp hold the
   current frame's record in every function that has a frame, and a leaf
   without one leaves its caller's; rbp is never allocated in mote prof's
   image, docs/x64.md §3), `_start` ends
   it with 0 on Linux, a Linux thread starts with 0, and on macOS dyld's
   and libSystem's frames end it.

### 2.5 The timer thread (Windows)

Windows has neither SIGPROF nor perf_event_open: its timer source is a
thread of the image that, every 1/HZ, suspends each thread that has run
a period of CPU time since its last sample (its `QueryThreadCycleTime`,
against a period measured at the start), reads its registers with
`GetThreadContext` and writes the same record §2.4's handler writes;
EVENT 5 (`SuspendThread`). Its default rate is 500 Hz, not 1000: a sample
there stops the thread for about 30 µs in a VM, so 1000 Hz would be over
3 % (test/prof/results.md). docs/windows.md §4.7 is its whole description.
`--source perf` is refused there as on macOS.

## 3. What the image writes

`__mote_prof_dump` runs once (a second call returns): it sets the stop
flag, disarms the timer, and writes to fd 2, through a 4 KiB buffer of
`.bss`:

    (an empty line)
    mote: prof begin 1 SOURCE EVENT HZ TEXT MAIN DS
    mote: prof s TID TASK TAG PC LR F0 F1 …
    …
    mote: prof end RECORDS LOST CPU_US

all numbers hex, without leading zeros. `1` is the format's version;
SOURCE 0 the timer, 1 perf; EVENT 0 to 3 as in §2.3, 4 the timer; HZ the
rate asked for; TEXT the runtime address of `.text`'s first byte (the
image may be moved: a Mach-O always is); MAIN main's thread (Linux: the
pid, which is main's tid; macOS: main's `tpidrro_el0`); DS the data
stacks' region (`__mote_ds`, 0 without). One `s` line per record, its
frames as many as it has (none: LR ends the line). CPU_US is the
process's user and system time from `getrusage`. The empty line ends a
line the program left open; mote prof does not pass it on.

## 4. The table

mote prof reads the lines that start `mote: prof ` (§3; at most
`PROF_LINE_MAX` = 1024 bytes a line, `PROF_STDERR_MAX` = 512 MiB in
all) and attributes each record:

1. **Addresses.** The slide is TEXT less the image's `.text` address; an
   address less the slide is in the image when it is in `.text`.
2. **Where it was.** The pc when it is in the image. Otherwise the
   sample was in a library (libSystem on macOS, the C library of a
   dynamic image): its place is the first return address that is in the
   image (lr when it is one, else the first frame in the image), and its
   self row says `(system)`.
3. **Return addresses.** lr counts as the caller only when it is in the
   image, the instruction before it is a call (AArch64 `bl`/`blr`; x86-64
   a `call rel32`, `call r64` or `call [rip + d]`), it is not F0, and it
   is not in the pc's own function (a function that has called since its
   entry holds a return address of its own in lr). Frames outside the
   image are dropped. A return address stands for its call: it is looked
   up 4 bytes back on AArch64, 1 on x86-64.
4. **Source functions.** Each place is looked up in the image's line
   table (`a64_image.lines`, the rows docs/debug.md's and
   docs/dwarf64.md's line programs are written from: the same table, read
   from the build rather than from the file): the last row at or before
   it in its function gives its file, line and column, and the program's
   syntax trees give the `fn` whose text holds that position, its
   **source function**, named as `mote ir` names functions without their
   instance (`std.http.read_request`, `os.kqueue.wait`, `main`'s own
   without a module). So code inlined into another function, and every
   instance of a generic or a `#[dispatch]` body, counts for the function
   it was written in. When that is not the image function's own source
   function (the place was inlined into it), the image function's comes
   after it, as its caller: a sample in `step` inlined into `walk` is
   `walk;step`. A place with no line (a runtime helper) is its image
   function (`__mote_memcpy`, `_start`).
5. **Tasks** (§5): a sample of main's thread with a task pointer is the
   task's whose state it points into: a static slot of `@F.slots`
   (instance = the slot; a task of one slot has no instance number), or
   an instance of a dynamic pool in its data stack (DS + the stack's base
   + instance × the instance's size); a pointer into neither is `(a task
   at 0xADDR)`. A sample with no task pointer is the executor's when one
   of its functions is in a module `exec.*` or the wake source's
   (`os.wake`, `os.kqueue`, `os.uring`, `os.epoll`); of those, the ones
   with a function that is a wait of the wake source (`os.wake.wait`,
   `os.kqueue.wait`, `os.uring.wait`, `os.epoll.wait`) are **the wait
   call**. A sample of another thread has no task here (`(other
   threads)`): a thread program's executor stores no task pointer (§5).
6. **Threads**: main's thread is `main`; another is named after the
   thread fn whose program one of its places is in (docs/threads.md §2:
   `threadK.` functions), `thread` when none is, with its tid on Linux,
   else numbered from 2 in the order the threads first appear.

### 4.1 The sections

    prof      lines.mt (linux-aarch64, perf cpu-clock at 1000 Hz, 19 samples over 2.000 s of CPU, 9 a second, 2 lost, 2 threads, 8192 bytes of image)
    self      samples        %  function                 line
                   16   84.2 %  count_newlines           lines.mt:30
                    2   10.5 %  fill                     lines.mt:61
                    1    5.3 %  count_newlines (system)  lines.mt:21
    total     samples        %  function
                   19  100.0 %  _start
    …

- the header: the program, the host, the source and its event (§3:
  `ITIMER_PROF`, `cycles`, `cycles (user)`, `cpu-clock`, `cpu-clock
  (user)`), the rate asked for, the samples, the CPU time and the rate
  that came, the samples lost, the threads that have samples, the
  image's bytes;
- **self**: per source function, the samples whose place is in it; its
  line is the line most of them were at. `(system)` rows (§4 rule 2) are
  separate, `NAME (system)`.
- **total**: per function, the samples it is anywhere in (its place, an
  image function a place was inlined into, a return address's), each
  sample once.
- **lines**: per source line of the samples' places.
- **tasks** (a program with async tasks only): each task, `NAME (K
  instances)` and then indented its instances, `NAME #I, mostly at
  STATE`, or a task of one slot as `NAME, mostly at STATE`, the state
  most of its samples were in (`start`, `point P` for tag 2 + P, `done`,
  `, cancelled` with the cancel bit); then `(executor) the wait call:
  FN`, `(executor)`, `(no task)`, `(a task at 0xADDR)` and `(other
  threads)` as they come.
- **threads** (when a thread other than main's has samples): each
  thread.

Rows are sorted by samples, most first, then by name. Percentages are of
all samples.

### 4.2 Folded stacks (`--flame`)

One line per distinct stack, `THREAD;TASK;F_outer;…;F_inner COUNT`,
sorted by text: the thread as its row names it; the task's instance (or
its row: `(executor) the wait call: FN`, `(executor)`, …) for a sample
of main's thread in a program with tasks, else `-`; then the sample's
functions from its outermost return address to its place. Any renderer
of Brendan Gregg's folded format reads it (`flamegraph.pl`, speedscope,
inferno).

## 5. The task pointer

With `program.prof` set (`prof_config` sets it for a profiling image),
the async lowering of main's program (not a thread program's: its statics
are its threads' blocks, and the handler reads one address) adds the
static `prof.task` (`usize`, `ir_program.prof_task`) and, around each
poll of a task the executor makes (`e_poll_slot`: a static slot's poll;
`e_poll_dyn`: each instance of a dynamic pool), stores the instance's
state address into it before the call and 0 after. These are IR stores,
so inlining a poll into the executor's loop keeps them. The handler reads
the static and, when it is not 0, the state's tag (docs/async.md §3: the
byte at offset 0); a sample's task is that state's instance (§4 rule 5).
The tag is that of the point the task was resumed from: a task's poll
writes its next tag when it suspends again.

`mote ir` and every other command build no task pointer: only a
profiling image has it.

## 6. The samples file

`--samples FILE` reads §3's lines from FILE (other lines ignored). In a
file written by hand an address may also be one of these, against the
file's TEXT and DS, so that a golden stays the same whatever the
addresses of its build:

- `@NAME` or `@NAME+OFF` (OFF hex): function or static NAME of the image;
- `@CALLER>CALLEE`: the return address of CALLER's first `bl`/`call` of
  CALLEE; `@CALLER>*` of its first call through a register;
- `=FILE:LINE` or `=FILE:LINE+OFF`: the first instruction of that source
  line (FILE as the table names it), plus OFF (`+4` on AArch64, `+1` on
  x86-64, for a frame's return address in that line);
- `%TASK#I`: instance I's state of task TASK (`%TASK` for instance 0);
- `ds+OFF`: DS + OFF.

`test/prof/` holds the goldens of `mote prof --samples`, a program and a
samples file each: the line counter's kernel on linux-aarch64 (the
dotprod body, fill inlined into main, a system row, another thread, lost
samples), the HTTP server on linux-x86_64 (serve instances, clients, the
wait call in io_uring, the executor, a pointer that is no task's), two
workers on macos-aarch64 (threads named after their thread fn, system
frames), the folded stacks, and the refusals (a part, perf on macOS, a
bad rate and event, an unknown symbol, a run without samples).

## 7. Done lines and where they are measured

`test/prof/run.sh MOTE ROOT` (./test/run.sh's `prof`) runs, for each
source that can run here: the line counter `test/prof/lines.mt` (the
bench/simd count_newlines kernel over a mebibyte in memory, so that no
system call's time is in it), more than 95 % of its samples in
count_newlines; the HTTP server `test/prof/http/` (test/os/http's serve
lines, under load from 8 client tasks of the same program making 15 000
requests each over keep-alive connections), its tasks section with serve
instances and the wait call; `test/prof/threads.mt`'s two workers named
(not on Linux's timer, §2.2); `test/prof/spin.mt`, which never ends,
stopped at `--until 1s` with its samples written; and a run's `--raw`
lines read back by `--samples` into `--flame -o`. The legs: macos-aarch64
natively (the timer); linux-aarch64 natively or in `MOTE_CONTAINER` (the
timer and perf; a container that refuses perf_event_open has its refusal's
words checked instead); with `PROF_VM` (a command that runs the image in a
VM itself, e.g. `podman machine ssh {image}`) linux-aarch64's perf source
there, without `--until` (its SIGTERM does not cross the command);
linux-x86_64 natively or in `MOTE_CONTAINER_AMD64` (with `--wake epoll`
there). Each skips with a line where it cannot run.

Measured on 2026-11-27 (every check passed):

| machine | host, source | count_newlines | HTTP: serve, the wait call |
|---|---|---|---|
| Apple M5, macOS 27.3 | macos-aarch64, timer | 99.3 % of 442 | 8 instances, 49 %; os.kqueue.wait 10 % |
| podman machine's container (Fedora 44 VM, kernel 7.2) | linux-aarch64, timer | 100.0 % of 375 | 8 instances, 57 %; os.uring.wait 4 % |
| the same container (`seccomp=unconfined`) | linux-aarch64, perf cpu-clock (user) | 100.0 % of 418 | 8 instances, 70 %; os.uring.wait 4 % |
| the podman machine's VM itself (`PROF_VM`) | linux-aarch64, perf cpu-clock (user) | 99.7 % of 357 | 8 instances, 77 %; os.uring.wait 2 % |
| amd64 container on the Mac (an emulator) | linux-x86_64, timer | 99.1 % of 847 | 8 instances, 73 %; os.epoll.wait 3 % |
| mote-perf (KVM VM, Debian 13, kernel 6.12) | linux-x86_64, timer | 100.0 % of 176 | 8 instances, 58 %; os.uring.wait 2 % |
| mote-perf | linux-x86_64, perf cpu-clock | 99.7 % of 711 | 8 instances, 57 %; os.uring.wait 4 % |
| mote-win (KVM VM, Windows Server 2025, 4 vCPUs; 2026-11-28) | windows-x86_64, timer thread (§2.5) at 1000 Hz | 100.0 % of 673 | 8 instances, 52 %; os.iocp.wait 0.6 % |

`test/prof/overhead.sh MOTE ROOT` measures the profiler's overhead on
this machine's host: the line counter built plain and as a profiling
image (`mote build --prof`), each run 15 times interleaved, the best and
the median wall-clock time of each (bench/simd/wall.c), the difference,
and the samples the profiled run took; under 3 % passes. Its lines, each
naming its machine, are in `test/prof/results.md` (`UPDATE=1`). At the
default rate every measured line is under 3 %: on the Mac the difference
is within the runs' noise; on mote-perf a perf sample costs about 6 µs
(the overflow, a signal through the VM, the handler and its `gettid`),
+1.2 % at 1000 a second, and 4000 a second there is at the line (+2.6 %
best, +3.1 % median), which is why the default rate is 1000.

## 8. The machines

- **macOS on Apple silicon** (the timer source): ITIMER_PROF gives fewer
  signals than asked, about 300 to 570 a second of CPU for 1000 and about
  570 to 1100 for 4000 (the kernel's statistics clock), each to the
  thread that was running.
- **Linux x86-64 in a KVM VM on a hybrid Intel CPU** (mote-perf, 4
  E-cores): KVM gives no virtual PMU there, so `cycles` cannot open
  (ENOENT) and the perf source falls back to `cpu-clock`;
  perf_event_paranoid 1 allows kernel time. **Hardware cycle sampling is
  not tested on any machine here**: nothing in the image differs but the
  attribute's type (0, `PERF_TYPE_HARDWARE`), and the fallback to the
  software clock is what every leg exercised.
- **Linux AArch64 in the podman machine's VM** (Fedora, applehv, kernel
  7.2): perf_event_paranoid 2 refuses kernel time and there is no PMU:
  the perf source runs as `cpu-clock (user)`, in the VM itself and inside
  its containers run with `--security-opt seccomp=unconfined` (the
  suite's `MOTE_CONTAINER`). The plan expected containers to refuse
  perf_event_open; with that seccomp option they do not.
- **linux-x86_64 in an amd64 container on the Mac**: the emulator has no
  perf_event_open (ENOSYS): the perf leg checks the refusal, the timer
  source runs.

## 9. Limits

| limit | value | what |
|---|---|---|
| `PROF_SAMPLES` | 262 144 | records in an image's buffer (§2.1) |
| `PROF_RECORD` | 256 | bytes of a record |
| `PROF_DEPTH` | 27 | frames of a record |
| `PROF_FRAME_GAP` | 16 MiB | the most from one frame record to the next (§2.4) |
| `PROF_RATE_MIN`, `PROF_RATE_MAX` | 100, 4000 | `--rate` |
| `PROF_LINE_MAX` | 1024 | bytes of a sample line |
| `PROF_STDERR_MAX` | 512 MiB | bytes of a run's profiler lines read, and of a samples file |
| `PROF_TOP` | 25 | rows of a section without `-v` |
| `PROF_FUNCS_MAX` | 65 536 | source functions of a program (the rest are named by their image function) |
| `PROF_THREADS_MAX` | 64 | threads numbered apart on macOS (the rest share the last number) |
