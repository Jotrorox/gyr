# std.os — the specification of `std/os/`

This file is the spec of `std.os`, the operating system to a hosted
program (Phase 4 task 81's first implementation, on macOS over the
manifest's libSystem imports; task 74's over Linux's raw system calls
behind the same names, with directories, maps, UDP, the wall clock and
signals on both), of its wake source, the trait the host's executor
sleeps in (docs/exec.md §16: kqueue on macOS, and on Linux task 75's
io_uring with epoll as the fallback a build chooses, §3.4), and of
std.net's handles on a host, which std.os's sockets implement (§12). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

What std.os rests on is the host's boundary (docs/host.md §9): the
manifest's `sys_*` wrappers, `hal.host`'s affine `Fd` and `Errno`, and
`hal.host`'s process built-ins (`exit`, `mem_u8`, `mem_u32`, `mem_word`,
`addr`, `addr_of`, `view`, `view_mut`, `wake_ring`, `ARGS`, `HANDLED`;
docs/host.md §9.1).
Nothing in `src/` knows std.os: no `os_*` built-in exists, and every call
std.os makes is an import (an `IRI_IMPORT` on macOS) or a system call
(`IRI_SYSCALL` on Linux) of the manifest. What the compiler does for
std.os is general: a signal's handler is an `#[isr]` fn (§10, docs/host.md
§16), and a map's slice is rooted at its handle (§9, docs/roots.md §5).

## 1. Modules

| module | file(s) | what |
|---|---|---|
| `os` | `std/os/os.gyr` | the list below; `Errno`, `Fd` |
| `os.sys` | `sys/path.gyr`, `sys/sys.macos.gyr`, `sys/sys.linux.gyr`, `sys/sys.windows.gyr` | the boundary std.os is written against (§2) |
| `os.wake` | `wake/wake.gyr`, `wake/source.macos.gyr`, `wake/source.linux.gyr` | `WakeSource`, `Interest`, `Io`, `Op`, the operations' table, the executor's source, a descriptor's wait and the submitted calls (§3) |
| `os.wake.linux` | `wake/linux/linux.gyr` | Linux's source as built: io_uring or epoll (§3.4) |
| `os.kqueue` | `kqueue/kqueue.gyr` | macOS's source: kqueue (§3.2) |
| `os.uring` | `uring/uring.gyr` | Linux's source: io_uring (§3.4) |
| `os.epoll` | `epoll/epoll.gyr` | Linux's fallback source: epoll (§3.3) |
| `os.iocp` | `iocp/iocp.gyr` | Windows's source: an I/O completion port, sockets' readiness by AFD polls (docs/windows.md §5.2) |
| `os.file` | `file/file.gyr` | `File` (§4) |
| `os.dir` | `dir/dir.gyr` | `Dir`, `Entry`, `Kind`; making and removing a directory (§4.1) |
| `os.mmap` | `mmap/mmap.gyr` | `Mmap`: a file mapped, its bytes a `&mapped [u8]` (§9) |
| `os.socket` | `socket/socket.gyr` | `SocketAddr`, `TcpListener` (§5) |
| `os.socket.tcp` | `socket/tcp/tcp.gyr` | `TcpStream`, a `std.stream.Stream` (§5) |
| `os.socket.udp` | `socket/udp/udp.gyr` | `Udp`, `Received` (§5) |
| `os.process` | `process/process.gyr` | `Command`, `Child`, `ExitStatus`, `Pipe` (§6) |
| `os.clock` | `clock/clock.gyr` | the monotonic and realtime clocks, `Instant`, `sleep`, `cpu_time`, `WallTime` (§6) |
| `os.env` | `env/env.gyr`, `env/env.windows.gyr` (the command line split, docs/windows.md §5.6) | the arguments (`Args`) and the environment (§6) |
| `os.stdio` | `stdio/stdio.gyr` | stdout, stderr, stdin (§6) |
| `os.signal` | `signal/signal.gyr` | `raise`, `send`, `id`; the handlers are `#[isr(SIG)]` fns (§10) |

A module directory's `NAME.macos.gyr`, `NAME.linux.gyr` and `NAME.host.gyr`
are the host family's files (docs/manifest.md §19, docs/host.md §14):
for a host whose OS is macOS, `NAME.macos.gyr` is loaded in place of a
`NAME.host.gyr` or `NAME.gyr` beside it, else `NAME.host.gyr`, else
`NAME.gyr`; a file of another stem in the directory is loaded for every
host. So `os.sys` is `path.gyr` everywhere and one `sys.OS.gyr` per OS;
every other module is one file for every host, written against
`os.sys`'s names. (Both Linux hosts share `sys.linux.gyr`: the x86-64
manifest declares the same wrappers over its own table, docs/host.md
§3.3; where the kernel's ABI differs, the manifest carries the difference:
`LINUX_O_DIRECTORY`, which `sys.linux.gyr`'s `O_DIRECTORY` is, and
`epoll_event`/`epoll_data`, which make and read the packed `struct
epoll_event` of x86-64 and the plain one of AArch64 for `os.epoll`,
docs/x64.md §1.)

Every module costs nothing when unused: a program that uses none of them
loads none, and one that uses `os.clock` alone links `clock_gettime` and
nothing else.

## 2. `os.sys`: the boundary in one set of names

`os.sys` is the only module of std.os that names the manifest's
wrappers. Its names, one file per operating system:

- **constants**: `O_RDONLY`, `O_WRONLY`, `O_RDWR`, `O_CREAT`, `O_TRUNC`,
  `O_APPEND`, `O_NONBLOCK`, `O_DIRECTORY`, `O_CLOEXEC`; `ENOENT`, `ESRCH`,
  `EINTR`, `E2BIG`, `EBADF`, `ECHILD`, `EAGAIN`, `ENOMEM`, `EEXIST`,
  `ENOTDIR`, `EISDIR`, `EINVAL`, `EMFILE`, `EPIPE`, `ENOTEMPTY`,
  `EINPROGRESS`, `EADDRINUSE`, `ECONNRESET`, `ETIMEDOUT`,
  `ECONNREFUSED`; `CLOCK_MONOTONIC`, `CLOCK_REALTIME`; `DT_DIR`, `DT_REG`,
  `DT_LNK` (a directory entry's kind, the same numbers on both) — each
  OS's own values (macOS's `EAGAIN` is 35, Linux's 11; macOS's
  `ECONNREFUSED` 61, Linux's 111; macOS's `CLOCK_MONOTONIC` 6, Linux's
  1), so a program compares an error with `sys.ENOENT`, never with a
  number;
- **files**: `open(path: &u8, flags, mode) -> Result<Fd, Errno>`
  (close-on-exec, again on `EINTR`), `read`, `write`, `pread`, `close(fd:
  Fd)`, `fsync`, `unlink(path: &u8)`, `mkdir(path, mode)`, `rmdir(path)`,
  `set_nonblocking`, `pipe(&mut [i32; 2])` (both ends close-on-exec),
  `file_size(&Fd) -> Result<u64, Errno>` (`fstat`'s `st_size`: at 96 in
  Darwin's struct stat, at 48 in Linux's on both architectures);
- **directories**: `DirStream` (affine), `DirEnt { len, kind }`,
  `dir_open(path: &u8)`, `dir_next(&mut DirStream, name: &mut [u8]) ->
  Result<Option<DirEnt>, Errno>` (the name copied into the caller's
  buffer, cut to it; `.` and `..` included), `dir_close` — Linux's
  holds the descriptor and a 2 KB buffer of `getdents64`'s records
  (`d_reclen` at 16, `d_type` at 18, the name at 19); macOS's a `DIR*`
  of `fdopendir` on a descriptor `open` made with `O_DIRECTORY` (so a
  missing directory is its `ENOENT`, a file its `ENOTDIR`), read by
  `readdir` (Darwin's struct dirent: `d_namlen` at 18, `d_type` at 20,
  the name at 21, read with `hal.host.mem_u8`);
- **maps**: `map(fd: &Fd, len, writable: bool) -> Result<usize, Errno>`
  (`mmap` of `len` bytes from offset 0, `MAP_PRIVATE`, `PROT_READ`, with
  `PROT_WRITE` too when `writable`: copy-on-write), `unmap(addr, len)`;
  `map_anon(len)`, zeroed memory of the process alone (`MAP_PRIVATE |
  MAP_ANON`, read and write; Windows: `VirtualAlloc`, committed) and
  `unmap_anon(addr, len)` (std.gpu's CPU backend's buffers, docs/gpu.md
  §11);
- **sockets** (IPv4 TCP and UDP): `sockaddr_in(ip, port, &mut [u8;
  16])`, `sockaddr_port`, `sockaddr_ip` (macOS's `struct sockaddr_in`
  begins with its length, Linux's does not: the layout is the OS file's),
  `tcp_socket()`, `udp_socket()` (close-on-exec, non-blocking: Linux's
  `SOCK_NONBLOCK | SOCK_CLOEXEC`, macOS's `fcntl`s; a macOS TCP socket
  gets `SO_NOSIGPIPE`), `reuse_addr`, `bind`, `listen`, `accept` (the
  connection made close-on-exec and non-blocking: `accept4` on Linux),
  `connect`, `socket_error` (`SO_ERROR`: how a non-blocking connect
  ended), `local_addr`, `shutdown_write`, `send(fd, data)` — a connected
  socket's write that is `EPIPE`, never `SIGPIPE`, when the peer is gone
  (Linux: `sendto` with `MSG_NOSIGNAL`; macOS: `write`, the socket being
  `SO_NOSIGPIPE`) — `send_to(fd, data, &[u8; 16])`, `recv_from(fd, buf,
  &mut [u8; 16])`;
- **processes**: `start_process(path: &u8, argv: usize, envp: usize,
  stdin: i32, stdout: i32, stderr: i32) -> Result<i32, Errno>` (§8),
  `waitpid(pid) -> Result<i32, Errno>` (the wait status, again on
  `EINTR`: `wait4` on Linux, `waitpid` on macOS);
- **signals**: `getpid()`, `kill(pid, sig: u8)`, `block_signals(set:
  u64) -> u64`, `unblock_signals(set)` (bit n − 1 for signal n:
  `rt_sigprocmask` with an 8-byte set on Linux, `sigprocmask` with
  Darwin's 32-bit one on macOS);
- **clocks**: `clock_ns(clock) -> u64`, `sleep_ns(ns)`, `cpu_time_us()`
  (`getrusage(RUSAGE_SELF)`: user plus system time);
- **paths** (`path.gyr`, every OS): `CPath`, `cpath(path: &[u8]) ->
  Result<CPath, Errno>` — the bytes and a NUL, at most `PATH_MAX` (1024)
  with it; a longer path or one holding a NUL is `Err(EINVAL)` — and
  `first(&CPath) -> &u8`, the address the OS reads.

A path crosses as the reference to its first byte (`&u8`, one word at
the boundary, docs/host.md §9), so a Gyr text (`&[u8]`, no NUL) is
copied into a `CPath` first. `open`'s mode and `fcntl`'s argument are
variadic C arguments, which Darwin passes on the stack: the manifest's
`VARIADIC` says so (docs/host.md §9), and without it a file `create`d
would get a mode of whatever was in a register.

## 3. The wake source (`os.wake`)

When no task is ready, the host's full executor (docs/exec.md §16)
blocks in its wake source until an operation a task started completes
or the timer queue's next deadline comes; an idle program uses no CPU.
The wake source is a trait, so each OS gives implementations and the
executor is written once: macOS's kqueue (§3.2), Linux's io_uring
(§3.4) and its fallback epoll (§3.3).

```
pub enum Interest { Read, Write }
pub struct Io { pub op: u8, pub fd: i32, pub addr: usize, pub len: u32, pub off: u64, pub flags: u32 }

pub trait WakeSource {
    fn open(&mut self) -> Result<(), Errno>
    fn arm(&mut self, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno>
    fn submit(&mut self, io: &Io, ud: u64) -> Result<(), Errno>
    fn cancel(&mut self, fd: i32, interest: Interest, ud: u64)
    fn wait(&mut self, timeout_us: i64)
    fn wait_fd(&mut self, fd: i32, interest: Interest) -> Result<(), Errno>
}
```

**Operations.** Whatever a task waits for in the wake source is an
operation, a slot of `os.wake`'s table: `OPS_MAX` (12 288) slots, each a
state (free, in flight, done), a result (`i32`), and a link of the free
list, in statics (`STATE`, `RES`, `NEXT`; 7 bytes a slot, in `.bss`, so
only the slots a program has used are resident). An operation's **user
data** is `(slot + 1) << 8 | (waker + 1)`: the slot, and the ready bit of
the task that waits (docs/exec.md §14.3), plus one (0: none). It crosses
the kernel in the event's or the SQE's user-data field and comes back
with the completion — the task parks with its waker in the user-data
field. A completion (`os.wake.complete(ud, res)`) marks the slot done
with `res` and sets the waker's ready bit; user data 0 is no operation
(a timeout's, a cancel's, a signal's event). The task, polled, finds its
own slot done and goes on — or not yet: the instances of a dynamic pool
share one waker (docs/exec.md §14.9), so each looks at its own slot, and
an instance whose slot is still in flight stays parked without a system
call. More than `OPS_MAX` in flight is `Err(EMFILE)`.

While it is in flight an operation is an affine `Op { ud, fd, kind }`
in the waiting future's state. Its closer is `os.wake.close`: a task
cancelled while it waits (`with_timeout`, a handle's `cancel`,
docs/async.md §7) closes it, and the closer has the source cancel it in
the kernel (`cancel`) — io_uring then waits until the kernel has
completed it — before the slot is free again. So a buffer a submitted
call writes is never written after its task is gone, and a slot is
never completed by a stale event.

**Two shapes.**

- *Readiness* (kqueue, epoll, and io_uring's `POLL_ADD` for what still
  waits by readiness): the task makes its non-blocking call; on `EAGAIN`
  it awaits `os.wake.ready(fd, interest)`, which takes a slot, arms the
  descriptor with its user data (`arm`) and suspends until the slot
  completes; then it makes its call again. A spurious poll finds its slot
  still in flight and stays parked.
- *Completion* (io_uring): the task submits the call itself
  (`os.wake.io(Io)`: a slot, `submit`, suspended until done) and the
  completion's result is the call's — a count, or −errno.
  `os.wake.recv`, `send`, `read`, `write` (at an offset, `AT_POSITION`
  for the descriptor's), `accept` and `connect` are its calls, one SQE
  each. A call's memory crosses as a number (`hal.host.addr`), which
  async lowering does not see: each of them uses its buffer again after
  its await, so the buffer and the caller's local it borrows stay in the
  task's state until the kernel is done with them; a connect's sockaddr,
  which the kernel reads when it takes the SQE, is submitted at once.

Where no executor runs (a plain `fn main`, `.block()`, a test),
`exec.event.executor()` is false and folded: nothing is submitted or
armed, and a wait is `wait_fd` on the spot.

The methods:

- `open`: the source made (once; again does nothing).
- `arm(fd, interest, ud)`: one readiness of `fd` for `interest`
  completes `ud`'s operation (with 0, or `POLL_ADD`'s mask).
- `submit(io, ud)`: a completion source queues the call (a readiness
  source has none: `Err(ENOSYS)`, and std.os never calls it there).
- `cancel(fd, interest, ud)`: `ud`'s operation will not complete after
  this returns, and the kernel touches none of its memory: kqueue deletes
  the event, epoll the registration, io_uring cancels and waits.
- `wait(timeout_us)`: blocks until an operation completes or
  `timeout_us` passes (−1: no limit), and completes every one that came.
- `wait_fd(fd, interest)`: blocks until `fd` allows `interest`, where no
  executor runs.

Each OS's file of `os.wake` names its implementation `Source` and its
empty value `EMPTY`; `os.wake` keeps one, `static var SOURCE: Source`,
and calls it only through functions generic over `W: WakeSource`, so a
`Source` that lacks a method of the trait is a type error at those calls
(dispatch is static, docs/bytes.md §6.1). `armed()` is whether any slot
is in flight.

### 3.1 What the executor and the descriptors' waits call

| function | caller | what |
|---|---|---|
| `wake.start()` | exec.full's `clock_start` | opens the source; a host that cannot open one cannot run the executor: one line on stderr and exit 71 (on io_uring the line says io_uring_setup failed and names `--wake epoll`) |
| `wake.armed()` | exec.full's `idle` | whether an operation is in flight |
| `wake.wait(t)` | exec.full's `idle` | `Source.wait(t)` |
| `async wake.ready(fd, interest)` | `accept`, `connect`, `read`, `write` and the udp and std.net waits | with an executor, a slot armed and awaited; without one, `Source.wait_fd` on the spot |
| `async wake.recv`, `send`, `read`, `write`, `accept`, `connect` | `os.socket.tcp`, `os.socket`, `os.file` on io_uring | one submitted call, its result |
| `wake.disarm(fd)` | a handle's close | nothing: no operation is in flight on a descriptor being closed (its task holds the handle; a cancelled one's closer cancelled it first) |

std.os's handles choose the shape when the program is built:
`if host.wake_ring() { if event.executor() { … } }` (both folded,
docs/host.md §9.1) takes the completion path on io_uring with an
executor, and the readiness loop otherwise, which is also what a call
the ring answers with `EAGAIN` falls back on. `socket.accept` first
takes a connection already waiting with a non-blocking `accept`, so a
server accepts a burst in one turn, and submits an `ACCEPT` only when
there is none.

The two-waiters check (docs/exec.md §14.6) does not see these waits:
each descriptor is inside an affine handle, which one task holds, so two
tasks waiting for one descriptor would have to share a handle the type
system does not let them share.

### 3.2 macOS: kqueue (`os.kqueue`)

`Kqueue { kq }`: the kqueue's descriptor (−1 until `open`). `arm` adds a
one-shot `EVFILT_READ` or `EVFILT_WRITE` event (`EV_ADD | EV_ONESHOT |
EV_RECEIPT`, its `udata` the user data) and reads its receipt back, so a
failed registration is its errno at once; `cancel` deletes it
(`EV_DELETE`). `wait` is one `kevent` with no changes and room for 128
events, its timeout the deadline's `timespec`; each event completes its
operation. `wait_fd` arms with no user data and waits for that event.

### 3.2a Signals and the sleep

A program that handles signals (§10) can be woken by one: its handler
sets a ready bit. Without care the executor would lose that wake if the
signal came after its test of the ready mask and before its wait. On a
host whose program handles signals, `hal.cpu.cli()` blocks the handled
signals and `sei()` lets them through (docs/host.md §16), so the
executor's test (`cli`, `take_ready`) runs with them blocked, and each
source lets them through for its wait alone:

- **kqueue**: `open` also registers each handled signal
  (`hal.host.HANDLED`) as an `EVFILT_SIGNAL` event (user data 0);
  `wait` unblocks the handled signals, calls `kevent`, and blocks them
  again. A signal that came while they were blocked is delivered at the
  unblock (its handler runs) and its event is in the queue, so `kevent`
  returns at once; one during the call ends it (`EINTR`).
- **epoll**: `wait` passes `epoll_pwait` a signal mask with nothing
  blocked: a pending signal is delivered as the call starts, which it
  ends with `EINTR`.
- **io_uring**: the same through `io_uring_enter`'s signal mask (its
  `sig` argument, an 8-byte `sigset_t` with nothing blocked, without
  `IORING_ENTER_EXT_ARG`): the sleep's `io_uring_enter` returns `EINTR`
  for a signal pending at its start or arriving during it.

The executor's end changes with it: with no ready task, no deadline and
nothing in flight, a program that handles a signal sleeps (until one
comes) rather than exit (docs/exec.md §16). test/os's signal programs run
on io_uring and on epoll (§11).

### 3.3 Linux's fallback: epoll (`os.epoll`)

`Epoll { ep }`. `arm` registers the descriptor with `EPOLLIN` or
`EPOLLOUT`, and `EPOLLONESHOT`, its data the user data (`EPOLL_CTL_ADD`,
or `EPOLL_CTL_MOD` on `EEXIST`: a one-shot registration stays in the
set, disabled); a descriptor is one registration, so arming it for
reading and writing at once leaves the later interest. `cancel` deletes
the registration. `wait` is one `epoll_pwait` with room for 128 events,
its timeout in milliseconds rounded up (a deadline is never early, and up
to a millisecond late); each event completes its operation.

epoll is the source a program is built for where the kernel has no
io_uring, or refuses it: `[target] wake = "epoll"` in gyr.toml or
`--wake epoll` (§3.4). It is also every Linux program's `wait_fd`: where
no executor runs nothing is submitted, so the wait on the spot is
`epoll_pwait` on one descriptor on either build, and a plain `fn main`
or a test makes no ring.

### 3.4 Linux: io_uring (`os.uring`)

Linux's wake source is io_uring, the host manifest's first wake kind
(`linux_aarch64`'s `wake: [WakeKind.IoUring, WakeKind.Epoll]`,
docs/host.md §3). Which one a program is built for is the compiler's
choice, never a run-time fallback: `--wake io_uring|epoll` on the command
line, else `[target] wake` of gyr.toml, else the manifest's first; a
kind the manifest does not list is an error naming those it does
(test/uring/err_wake.gyr, test/uring/badtoml/). The choice is
`hal.host.wake_ring()`, an intrinsic the lowering folds like
`exec.event.exec_full()`, so `os.wake.linux`'s `Linux { u: Uring, e:
Epoll }` lowers only the branch the program takes: a program's executor
carries io_uring's code or epoll's, never both. `gyr size --host`
prints the choice on its last line, `wake source: io_uring` or `wake
source: epoll (the fallback)` (test/uring/wake_size.gyr,
test/uring/toml_wake/).

**The ring.** One per executor: its state is the `Uring` in os.wake's
`SOURCE`, a program's statics, so task 76's workers, each a program with
an executor of its own, each have their own. `open` is
`io_uring_setup(1024, …)` with `IORING_SETUP_CQSIZE` and 16 384
completion entries (room for a completion of every slot the table can
have in flight, so the completion ring never overflows); the SQ and CQ
rings (one map with `IORING_FEAT_SINGLE_MMAP`) and the SQE array are
mapped `MAP_SHARED | MAP_POPULATE`, and the SQ array is written once,
each submission slot's index its own. `Uring` keeps where the kernel's
heads and tails are, its own submission tail and completion head, and
the deadline's `timespec`.

**Submitting.** `arm` (a one-shot `IORING_OP_POLL_ADD` with `POLLIN` or
`POLLOUT`) and `submit` (the call's opcode — `RECV`, `SEND`, `READ`,
`WRITE`, `ACCEPT` with `SOCK_NONBLOCK | SOCK_CLOEXEC`, `CONNECT` — its
descriptor, address, length, offset and flags) write the next SQE, its
user data the operation's, and move the submission tail; nothing enters
the kernel then. When the ring is full, what is queued is submitted
first (`io_uring_enter` with no wait). The SQ tail is stored for the
kernel just before each `io_uring_enter`, which reads it on this thread.

**The sleep.** `wait(t)` queues, when there is a deadline, an
`IORING_OP_TIMEOUT` for `t` µs that one completion ends too (`off` 1, user
data 0: a sleep that a completion ended leaves no timer behind; timers go
through the ring), then makes one `io_uring_enter` that submits
everything queued and waits for one completion (`IORING_ENTER_GETEVENTS`,
`min_complete` 1, the signal mask of §3.2a). Then every completion on the
ring is taken: the CQ tail read with one 32-bit load (`hal.host.mem_u32`)
and a fence after it (the entries are read after the tail that publishes
them), each entry's user data and result completed, a fence, and the CQ
head stored for the kernel (byte by byte, low byte first, so the kernel
never sees a head ahead of the real one).

**Cancelling.** `cancel(…, ud)` queues an `IORING_OP_ASYNC_CANCEL` of
`ud` and enters the kernel, taking completions, until `ud`'s own has
come (`-ECANCELED`, or its result if it finished first). `wait_fd` —
not used by os.wake.linux, which waits on the spot with epoll — is a
`POLL_ADD` and completions until it came.

**When the kernel refuses.** Docker's and podman's default seccomp
profiles block the `io_uring_*` system calls (`ENOSYS`, or `EPERM`), and
on an SELinux host (Fedora CoreOS, podman's machine) the container's
label denies `io_uring_setup` too (`EACCES`). A program built for
io_uring then cannot start its executor: `wake.start` prints `gyr:
io_uring_setup failed: …` and exits 71. A container that runs io_uring
programs is started with `--security-opt seccomp=unconfined` (or a
profile that allows the three calls) and, on an SELinux host, `--security-opt
label=disable`; `GYR_CONTAINER` for the suite carries both (docs/host.md
§10). `os.uring.probe()` asks for a ring (and closes it): test/uring's
script runs test/uring/probe.gyr where its io_uring leg runs and fails
with its line — never falls back to epoll — when there is none.

### 3.5 The 10 000-connection echo (Phase 4 task 75's Done lines)

`test/uring/echo` is a TCP echo server with a task per connection: a
`#[pool(dynamic, stack = conns)]` of instances holding a 64-byte buffer
and the stream (208 bytes each on io_uring), its stack 2304 KB (a host's
pinned stack is a reservation, docs/stacks.md §11.1, and a host's pool
up to 65 535 instances, docs/async.md §6). It listens on two free ports
of 127.0.0.1; test/net/netclient.c's socket mode (the Phase 3 test
client, `netclient -c N -r ROUNDS sock PORT CTLPORT`) makes 10 000
connections, at most 64 connects in flight, holds them all open, sends a
32-byte message on every one three times and compares each echo, then
makes one connection to the control port, where the server — every
connection still open and silent — measures itself over two seconds
idle: its CPU time (`os.process.cpu_us`, utime + stime of
/proc/self/stat on Linux, getrusage on macOS, §6) and its resident set
(`os.process.resident_kb`, VmRSS of /proc/self/status; ru_maxrss on
macOS), and sends the line back.

`test/uring/run.sh` runs it on three legs — linux-aarch64 on io_uring,
linux-aarch64 built `--wake epoll`, macos-aarch64 on kqueue (Linux
natively on AArch64 or in `GYR_CONTAINER`, with a static
linux-aarch64 build of netclient.c by `$LINUX_CC` or `zig cc -target
aarch64-linux-musl`; a leg that cannot run here is skipped with a line)
— and gates each: the text `gyr size --host` prints ≤ 32 768 bytes,
10 000 connections at once with none refused, resident ≤ 4096 KB, 0 %
CPU while idle; and on each leg test/uring/ops/ops.gyr's lines (files by
`read_async`/`write_async`, three deadlines through the timer queue, a
read cancelled in flight by `with_timeout` and the connection read
again, 100 operations over 50 connections at once) against
`ops/ops.run.expected`. Before the io_uring leg it probes for the ring
(§3.4). Its numbers, committed in `test/uring/results.txt` (`UPDATE=1`):

| leg | code | connections | resident | CPU over 2 s idle |
|---|---|---|---|---|
| linux-aarch64, io_uring (container) | 19 560 B | 10 000 | 2 476 KB | 0 µs (0 %) |
| linux-aarch64, epoll (container) | 17 676 B | 10 000 | 1 836 KB | 0 µs (0 %) |
| macos-aarch64, kqueue (M-series Mac) | 17 688 B | 10 000 | 3 152 KB (peak) | 36 µs (0 %) |

The io_uring leg's resident set is epoll's and the ring's maps: 256 KB
of completion entries and 64 KB of SQEs, mapped populated. In the podman
machine the 10 000 connections are made in about 0.06 s and each round
of 10 000 echoes takes 0.03 s on either Linux source.

## 4. `os.file`

```
pub affine struct File { fd: Fd }
pub fn open(path: &[u8]) -> Result<File, Errno>        // reading
pub fn create(path: &[u8]) -> Result<File, Errno>      // writing, created or emptied, mode 0644
pub fn append(path: &[u8]) -> Result<File, Errno>      // writing at its end, created
pub fn open_with(path: &[u8], flags: i32, mode: u32) -> Result<File, Errno>
pub fn read(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno>      // 0 at the end
pub fn read_at(f: &File, buf: &mut [u8], offset: u64) -> Result<usize, Errno>
pub fn read_all(f: &mut File, buf: &mut [u8]) -> Result<usize, Errno>  // until full or the end
pub fn write(f: &mut File, data: &[u8]) -> Result<(), Errno>          // all of it
pub async fn read_async(f: &File, buf: &mut [u8], offset: u64) -> Result<usize, Errno>
pub async fn write_async(f: &File, data: &[u8], offset: u64) -> Result<(), Errno>   // all of it
pub fn sync(f: &File) -> Result<(), Errno>
pub fn size(f: &File) -> Result<u64, Errno>                         // fstat's st_size
pub fn fd(f: &File) -> &Fd                                          // borrowed (os.mmap maps it)
pub fn raw(f: &File) -> i32
pub fn of_fd(fd: Fd) -> File
pub fn close(f: File) -> Result<(), Errno>
pub fn remove(path: &[u8]) -> Result<(), Errno>
```

A `File` holds an affine `Fd`, so it is affine: `close` takes it by
value, and a second `close` of the same `File` — or a read after the
close — is the affine checker's error at compile time
(`test/os/err_double_close.gyr`). `close` is the type's closer
(docs/async.md §7): a cancelled task that held a `File` closes it. Every
call is again on `EINTR`; reads and writes block the thread, since a
regular file is always ready (kqueue and epoll have nothing to wait for
on one). `read_async` and `write_async` are the File futures of §3: on
io_uring with an executor each is one submitted `IORING_OP_READ` or
`IORING_OP_WRITE` at the offset (a short write goes on from where it
ended), the task parked until it completes and the executor's other
tasks running meanwhile; elsewhere they are `read_at` and `pwrite` on
the spot (test/uring/ops/ops.gyr).

### 4.1 `os.dir`

```
pub affine struct Dir { s: sys.DirStream }
pub enum Kind { File, Dir, Link, Other }
pub struct Entry { pub len: usize, pub kind: Kind }
pub fn open(path: &[u8]) -> Result<Dir, Errno>
pub fn next(d: &mut Dir, name: &mut [u8]) -> Result<Option<Entry>, Errno>
pub fn close(d: Dir) -> Result<(), Errno>
pub fn create(path: &[u8]) -> Result<(), Errno>    // an empty directory, mode 0755
pub fn remove(path: &[u8]) -> Result<(), Errno>    // an empty directory
```

`next` gives the entries in the file system's order, `.` and `..` left
out, each name copied into the caller's buffer and cut to it
(`name[0..e.len]`), its kind from the entry's `d_type` (`Other` where the
file system does not say). A `Dir` is affine, its `close` its closer; a
second `close`, or a `next` after it, is the affine checker's error
(`test/os/err_dir_twice.gyr`). `remove` of a directory that holds an entry
is `Err(ENOTEMPTY)`.

## 5. `os.socket`, `os.socket.tcp`, `os.socket.udp`

```
pub struct SocketAddr { pub ip: [u8; 4], pub port: u16 }
pub fn localhost(port: u16) -> SocketAddr            // 127.0.0.1
pub fn any(port: u16) -> SocketAddr                  // 0.0.0.0
pub affine struct TcpListener { fd: Fd }
pub fn listen(addr: SocketAddr) -> Result<TcpListener, Errno>     // SO_REUSEADDR, backlog BACKLOG (4096, the kernel caps it)
pub fn local_addr(l: &TcpListener) -> Result<SocketAddr, Errno>  // the port of listen(localhost(0))
pub async fn accept(l: &mut TcpListener) -> Result<tcp.TcpStream, Errno>
pub fn close(l: TcpListener)

// os.socket.tcp
pub affine struct TcpStream { fd: Fd }
pub async fn connect(addr: socket.SocketAddr) -> Result<TcpStream, Errno>
pub async fn read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, stream.Error>
pub async fn write(s: &mut TcpStream, data: &[u8]) -> Result<(), stream.Error>
pub fn shutdown(s: &TcpStream) -> Result<(), Errno>   // no more writes; the peer reads 0
pub fn of_fd(fd: Fd) -> TcpStream
pub fn close(s: TcpStream)
```

Every socket is non-blocking and close-on-exec. `accept`, `connect`,
`read` and `write` wait as §3.1 says: in the wake source on the
executor, so an idle server is asleep; on the spot under `.block()`.
`connect` starts the connection (`EINPROGRESS`), waits until the socket
is writable, and reads its `SO_ERROR` to learn the result (0: made; a
refused one is `Err(ECONNREFUSED)`).
`TcpStream` has `std.stream.Stream`'s three methods, so std.http's
server and client run over it (docs/http.md §2); its errors are the
trait's: `ETIMEDOUT` is `Timeout`, any other error `Reset`. Its write is
`os.sys`'s `send`, so a peer that has gone is `Reset`, not a signal.

```
// os.socket.udp
pub affine struct Udp { fd: Fd }
pub struct Received { pub len: usize, pub peer: socket.SocketAddr }
pub fn bind(addr: socket.SocketAddr) -> Result<Udp, Errno>          // port 0: a free one
pub fn local_addr(u: &Udp) -> Result<socket.SocketAddr, Errno>
pub async fn send_to(u: &mut Udp, data: &[u8], to: socket.SocketAddr) -> Result<(), Errno>
pub async fn recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<Received, Errno>  // cut to buf
pub fn close(u: Udp)
```

A `Udp` is affine and non-blocking: `send_to` waits while the socket's
buffer is full and `recv_from` until a datagram is queued, in the wake
source on the executor and on the spot under `.block()`; a datagram
longer than the buffer is cut to it (`len` is what was copied).

## 6. `os.process`, `os.clock`, `os.env`, `os.stdio`

**Processes.** A `Command` is a program's path (argument 0), its
arguments, and the descriptors the child's stdin and stdout are, copied
into a buffer of `ARGV_BYTES` (4096) with each NUL; at most `ARGV_MAX`
(32) arguments (past either, `start` gives `Err(E2BIG)`; one holding a
NUL, `Err(EINVAL)`):

```
pub fn command(path: &[u8]) -> Command
pub fn arg(c: &mut Command, a: &[u8])
pub fn stdin(c: &mut Command, f: &file.File)
pub fn stdout(c: &mut Command, f: &file.File)
pub fn stderr(c: &mut Command, f: &file.File)
pub fn start(c: &Command) -> Result<Child, Errno>   // with this program's environment
pub affine struct Child { pid: i32 }
pub fn id(c: &Child) -> i32
pub fn wait(c: Child) -> Result<ExitStatus, Errno>  // blocks
pub struct ExitStatus { pub code: i32, pub signal: i32 }   // code -1 when a signal ended it
pub fn success(s: &ExitStatus) -> bool
pub affine struct Pipe { pub read: file.File, pub write: file.File }
pub fn pipe() -> Result<Pipe, Errno>
pub fn exit(status: i32) -> never                   // hal.host.exit
pub fn cpu_us() -> u64                              // this process's CPU time, µs
pub fn resident_kb() -> u64                         // this process's resident set, KB
```

`start` builds the C argv (a NULL-terminated array of the strings'
addresses, `hal.host.addr`) and passes `envp` as the process got it
(`os.env.envp()`). A pipe's ends are close-on-exec, so the child keeps
only what `stdin`/`stdout`/`stderr` put on its 0, 1 and 2. How the child
is started differs per OS (§8). `wait` blocks the thread (a wait in the
wake source, `EVFILT_PROC` or a pidfd, is not written: §7).

`cpu_us` and `resident_kb` are the process measuring itself (os.sys's
`stat_cpu_us` and `resident_kb`): on Linux utime + stime of
/proc/self/stat (its 14th and 15th fields, whole ticks of 10 ms) and
VmRSS of /proc/self/status (now), read with `open`/`read` of os.sys; on
macOS, which has no /proc, getrusage's user and system time and its
`ru_maxrss` (the peak, in bytes on Darwin). test/uring/echo reports both
(§3.5).

**Clocks.** `monotonic_ns()`, `monotonic_us()` (`CLOCK_MONOTONIC`, which
never goes back: the executor's clock, docs/exec.md §16), `realtime_ns()`
(the wall clock since 1970), `Instant` with `now()`, `elapsed(&i) ->
Duration` and `between(&a, &b)`, `sleep(d)` (the whole thread: a task
awaits `hal.timer.after` instead), and `cpu_time() -> Duration`, the
CPU time the process has used (what `test/os/idle.gyr` measures the
executor's sleep with). The wall clock as a calendar: `wall() ->
WallTime`, now in UTC, and `civil(ns) -> WallTime` for nanoseconds since
1970 (`WallTime { year, month, day, hour, minute, second, nanos }`, the
proleptic Gregorian calendar by days-from-civil's inverse in 400-year
eras; leap seconds are not counted, as the OS does not count them).

**Arguments and environment.** `count()`, `arg(i, &mut buf) ->
Option<usize>` (argument `i` copied into `buf`, cut to it: the bytes
copied; `arg_len(i)` its length), `get(name, &mut buf) -> Option<usize>`
(the variable's value, cut likewise; `None` when it is not set),
`envp()`, and the arguments one after another: `args() -> Args`, `next(&mut
Args, &mut buf) -> Option<usize>`, argument 0 first. They read `hal.host.ARGS` and the strings where the OS put
them (`mem_word`, `mem_u8`), so one file serves both hosts: on Linux
`_start` takes argc, argv and envp from the initial stack, on macOS dyld
passes them to it — and only in a program that reads `ARGS`
(docs/host.md §10.1).

**Standard streams.** `out(data)`, `err(data)`, `write_out(data) ->
Result<(), Errno>`, `read_in(&mut buf)`: straight to the descriptor,
whole, nothing buffered. `stdout()` and `stderr()` are the streams as
byte sinks, `struct Stdout`, whose `write(&mut s, data) -> bool` makes
them `fmt.sink.Write`s (docs/fmt.md §11.5): `sink.print(&mut
stdio.stdout(), "n = {}\n", n)`.

**Standard streams.** `out(data)`, `err(data)` (all of it, an error
dropped), `write_out(data) -> Result<(), Errno>`, `read_in(&mut buf) ->
Result<usize, Errno>`. Nothing is buffered, so nothing is lost when the
process ends. One file for both hosts (`sys_write` and `sys_read` are
both manifests').

## 7. Not yet

A module that is not written for an OS has, as its file for that OS,
only

```
pub const PENDING: Str = "WHY"
```

and its use is one error, at the `use`, giving WHY (`modules_require`,
`src/modreq.c`). Every module of std.os is written for macOS and for
Linux (task 74 replaced the Linux files that held a reason with the
names of `sys.linux.gyr`), and for Windows (task 92: `sys.windows.gyr`,
`env.windows.gyr`, the IOCP wake source `os.iocp`; docs/windows.md §5).
No module of std.os holds a reason now; `test/os/err_windows_pending.gyr`
is gone with the last.

Not written: a child's `wait` in the wake source (`EVFILT_PROC`, a
pidfd); IPv6; `abort` as a reset (`SO_LINGER` 0); `rename`, `stat` of a
path, symbolic links; the hosted Linux HAL of task 80 (`std/hal/linux/`,
drafted against an earlier sketch of std.os — `os.iouring`, `os_*`
built-ins that were never lowered — and to be written again over this
API); threads (task 76).

## 8. Starting a child

On macOS `start_process` is `posix_spawn` with file actions that `dup2`
the given descriptors onto 0, 1 and 2. Linux has no such system call: the
Linux file forks — `clone(SIGCHLD, 0, 0, 0, 0)`, the child a copy of the
process with its own memory, so nothing it does reaches the parent's
statics or stacks — and the child puts the descriptors in place (`dup3`,
or, for a descriptor already the one it is to be, `F_SETFD` 0 so that it
survives the exec) and calls `execve`. Before the fork the parent makes a
close-on-exec pipe: an `execve` that fails writes its errno (four bytes)
into it and the child ends with `exit_group(127)`; one that succeeds
closes it with the exec. The parent closes the write end and reads: end of
file is a started child, four bytes are `Err(errno)` after the child is
reaped — so a program that is not there is `Err(ENOENT)` on both hosts,
as posix_spawn gives it. (A fork, not `vfork` or `CLONE_VM`: the child
runs Gyr code between the fork and the exec, which must not write the
parent's stack.)

## 9. `os.mmap`: a file in memory

```
pub affine struct Mmap { addr: usize, len: usize, writable: bool }
pub fn map(f: &file.File) -> Result<Mmap, Errno>        // the whole file, read-only
pub fn map_copy(f: &file.File) -> Result<Mmap, Errno>   // the whole file, copy-on-write
pub fn bytes(m: &Mmap) -> &mapped [u8]
pub fn bytes_mut(m: &mut Mmap) -> Option<&mut mapped [u8]>   // None for a read-only map
pub fn len(m: &Mmap) -> usize
pub fn unmap(m: Mmap) -> Result<(), Errno>
```

A map is private (`MAP_PRIVATE`): `map`'s read-only, `map_copy`'s
copy-on-write — writable, and what is written is this process's alone,
the file unchanged. The file may be closed once it is mapped. An empty
file is an `Mmap` of no bytes and no mapping (`mmap` refuses a length of
0). `bytes_mut` of a read-only map is `None`: its pages would fault.

**The slice and its lifetime.** The bytes are a slice in the `mapped`
memory space, `&mapped [u8]`; a function that takes `&[u8]` (no space
named) takes it as any slice, so `str.eq`, `stdio.out` and std.http read
it directly. It is made by `hal.host.view(owner, addr, len)` (and
`view_mut`), a cast and a slice (docs/host.md §9.1), whose first argument
is the handle that owns the mapping: root inference roots the slice at
what that argument points to, **interior** (docs/roots.md §5). So, under
the language's rules and with no annotation:

- the slice cannot be stored where it would outlive its `Mmap` (a
  static, a longer-lived local: S1), returned past it (S2), or carried
  out of its block (S3) — `test/os/err_mmap_escape.gyr`;
- `unmap` takes the `Mmap` by value, a move, and **a move of an affine
  local is a truncation point of it** (docs/roots.md §5): every
  interior reference rooted at it ends there, so a read through the slice
  after the unmap, of memory no longer mapped, is a compile-time error
  naming the move, not a fault at run time (`test/os/err_mmap_unmapped.gyr`);
- an `Mmap` is affine: a second `unmap` is the affine checker's error
  (`test/os/err_mmap_twice.gyr`), not a `munmap` of whatever is mapped
  there by then.

Any move of the `Mmap` ends its slices, not unmap's alone: bound to
another name (`let n = m`), assigned, put in a struct literal or passed
by value to any function, the map could be unmapped through the new
owner where root inference does not look, so the move is where the
slices of the old name end (`test/os/err_mmap_moved.gyr`); the new owner's
`bytes` gives a slice of its own.

## 10. Signals: `#[isr(SIG)]` and `os.signal`

A host's vector table is its manifest's `SIGNALS` (docs/host.md §2, §16):
an `#[isr(SIGINT)]` fn is SIGINT's handler. `_start` installs every one
the program binds before main (rt_sigaction on Linux, sigaction on
macOS), with the handled signals blocked while one runs, so handlers do
not nest, as an MCU's ISRs do not. The front end holds a handler to the
ISR rules (docs/calls.md §2): it calls only `#[isr_safe]` functions, and
what it shares with the rest of the program is an `Atomic<T>` or a
`Critical<T>` (`test/os/err_signal_unsafe.gyr`, `err_signal_static.gyr`).
A name that is not in `SIGNALS` (`err_signal_unknown.gyr`), one that is
not catchable, and two handlers of one signal (`err_signal_twice.gyr`) are
refused at the attribute.

On a host whose program handles signals an interrupt is a signal:
`hal.cpu.cli`/`sei` and `mask`/`unmask` block and let through the handled
signals (docs/host.md §16), so a `Critical<T>`'s section and the sync
primitives' masked sections (`exec.full.Signal`'s `signal`, `#[isr_safe]`)
hold against a handler as they hold against an ISR on a part; a program
without handlers pays nothing (they stay empty). A handler's usual work
is a flag and a wake — `exec.event.wake()`, or a `Signal`'s `signal(v)` —
and the executor's sleep lets the handled signals through without losing
one (§3.2a).

```
// os.signal
pub fn id() -> i32                                 // this process's id
pub fn raise(sig: u8) -> Result<(), Errno>         // to this process: handled before it returns
pub fn send(pid: i32, sig: u8) -> Result<(), Errno>
```

`sig` is the manifest's number (`SIGINT`, `SIGTERM`, …: a host
manifest's constants are names every module sees, docs/host.md §2). A
signal a single-threaded process sends itself is delivered before
`kill` returns, so after `raise` its handler has run.

## 11. Tests

- `test/os/proj/` (a project whose gyr.toml names macos-aarch64; `gyr
  test --host HOST` builds its tests for each host): 32 tests — files
  written, read back, read at an offset and at the end, appended to,
  sized, synced and removed, a missing file, a path holding a NUL, a
  directory opened for writing; directories made, read, refused while
  not empty, missing, a file opened as one, made twice; maps read-only and
  copy-on-write (the file unchanged), a read-only map not writable; a
  pipe through a child (`/bin/sh -c`) and its status, a child's stderr, a
  child ended by a signal, a program that is not there, too many
  arguments, an argument holding a NUL; a raised SIGINT handled by the
  test image's `#[isr(SIGINT)]` fn, `signal.send` ending a child, a
  process that is not there; a TCP exchange and a refused connection, a
  UDP datagram each way and one cut to its buffer, under `.block()`; the
  clocks, civil dates, the arguments through `Args`, a variable not set.
  Its files are golden `gyr check` cases too. (They are not in std/:
  `gyr test std` runs every test directory of std/ for a part.)
- `test/os/run.sh` (`./test/run.sh`'s `os`): on macos-aarch64 natively
  and on linux-aarch64 natively or in `GYR_CONTAINER`, each program
  against `CASE.HOST.expected` — `echo.gyr`, a TCP echo between two tasks
  on the executor; `idle.gyr`, a task asleep for a second in
  `hal.timer.after` under 20 ms of CPU time; `ticks.gyr`, three tasks'
  deadlines in order; `sleep.gyr`, `.block()` and `clock.sleep` asleep;
  `args.gyr`, arguments and a variable through `gyr run -- …`;
  `files.gyr`, a file sorted by a child; `mmap.gyr`, a file written and
  read back through `Mmap`, read-only, copy-on-write and empty;
  `pipe.gyr`, a pipe through a child process (its stdin, stdout and
  stderr pipes, its status); `dir.gyr`, a directory listed and removed;
  `udp.gyr`, a UDP echo between two tasks; `netudp.gyr`, std.net's `Udp`
  on the host; `wall.gyr`, the calendar; `sigint.gyr`, a SIGINT the
  program sends itself, handled by its `#[isr(SIGINT)]` fn, with a
  `Critical` shared with main; `sigexec.gyr`, a SIGINT from a child
  waking a task while the executor sleeps; `sigterm.gyr`, two handlers and
  two signals, the executor asleep between; `http/http.gyr`, the Phase 3
  web server (§12) answering a client task over a real socket — then
  proj/'s tests against `proj.HOST.expected`, and the web server's serve
  lines against test/http/gate/net.gyr's. On linux-aarch64 the programs
  run on io_uring (the manifest's first wake kind), and those that wait
  in the wake source — `idle`, `ticks`, `sleep`, `echo`, `pipe`, `udp`,
  `netudp`, the three signal programs and `http` — again built `--wake
  epoll`, against the same lines. The skips are lines, never silent.
- `test/uring/run.sh` (`./test/run.sh`'s `uring`): §3.5's echo with
  10 000 connections and `ops/ops.gyr` on io_uring, epoll and kqueue, the
  ring probed first; golden cases of the choice of source
  (`err_wake.gyr`, `wake_size.gyr`, `toml_wake/`, `badtoml/`) and
  `echo/src/main.gyr`'s `gyr size --tasks` (a pool of 11 342 instances).
- The compile errors, golden `gyr check` cases: `err_double_close.gyr`
  (a `File` closed twice), `err_dir_twice.gyr`, `err_wait_twice.gyr`,
  `err_udp_twice.gyr`, `err_mmap_twice.gyr` (each handle affine),
  `err_mmap_unmapped.gyr`, `err_mmap_moved.gyr` and `err_mmap_escape.gyr`
  (§9),
  `err_signal_unknown.gyr`, `err_signal_twice.gyr`,
  `err_signal_unsafe.gyr`, `err_signal_static.gyr` (§10),
  and on Windows the legs of `run.sh` (docs/windows.md §8).

## 12. std.net on a host: the Tier 3 implementation

std.net (docs/net.md) is Gyr's own TCP/IP stack on a part; its handles
— `listen`, `accept`, `connect`, a `TcpStream`'s `read`, `write`,
`close`, `abort`, `net.udp`, `send_to`, `recv_from`, … — are the network
API a program is written against. On a host the same package has, as
host family files (`std/net/src/NAME.host.gyr`, loaded for a host in
place of `NAME.gyr`, docs/host.md §14), an implementation of those
handles over std.os's sockets: the stack's work (ARP, IPv4, TCP's state
machine, the DHCP client, the task that owns the device) is the OS's, so
`arp`, `ip`, `tcp` and `wire` have empty host files, `dhcp()` does
nothing and `up()` gives the host's address (127.0.0.1 until
`set_addr`). The names and types are the stack's (docs/net.md §14), so a
program — std.http's keep-alive server among them, over `net.TcpStream`
— builds for a host unchanged: `test/os/http/http.gyr` is
test/http/gate/net.gyr's serve lines, compared line for line by run.sh,
answering a client task over the loopback interface on both hosts. What
the host implementation leaves out is what only a stack has: `input`,
`output`, `poll`, `service`, `run` (a host program has no device to give
the stack), `state`, `established`, `readable`, `writable`, `in_use`,
and the `try_connect` form; `abort` closes as `close` does.
