# std.os — the specification of `std/os/`

This file is the spec of `std.os`, the operating system to a hosted
program (Phase 4 task 81's first implementation, on macOS over the
manifest's libSystem imports), of its wake source, the trait the host's
executor sleeps in (docs/exec.md §16), and of the API task 74 implements
again over Linux's raw system calls behind the same names (and task 75's
io_uring behind the same trait). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

What std.os rests on is the host's boundary (docs/host.md §9): the
manifest's `sys_*` wrappers, `hal.host`'s affine `Fd` and `Errno`, and
`hal.host`'s process built-ins (`exit`, `mem_u8`, `mem_word`, `addr`,
`addr_of`, `ARGS`; docs/host.md §9.1). Nothing in `src/` knows std.os:
no `os_*` built-in exists, and every call std.os makes is an import (an
`IRI_IMPORT` on macOS) or a system call (`IRI_SYSCALL` on Linux) of the
manifest.

## 1. Modules

| module | file(s) | what |
|---|---|---|
| `os` | `std/os/os.mt` | the list below; `Errno`, `Fd` |
| `os.sys` | `sys/path.mt`, `sys/sys.macos.mt`, `sys/sys.linux.mt` | the boundary std.os is written against (§2) |
| `os.wake` | `wake/wake.mt`, `wake/source.macos.mt`, `wake/source.linux.mt` | `WakeSource`, `Interest`, the executor's source, a descriptor's wait (§3) |
| `os.kqueue` | `kqueue/kqueue.mt` | macOS's source: kqueue (§3.2) |
| `os.epoll` | `epoll/epoll.mt` | Linux's source: epoll (§3.3) |
| `os.file` | `file/file.mt` (`file.linux.mt`: pending) | `File` (§4) |
| `os.socket` | `socket/socket.mt` (`socket.linux.mt`: pending) | `SocketAddr`, `TcpListener` (§5) |
| `os.socket.tcp` | `socket/tcp/tcp.mt` (`tcp.linux.mt`: pending) | `TcpStream`, a `std.stream.Stream` (§5) |
| `os.process` | `process/process.mt` (`process.linux.mt`: pending) | `Command`, `Child`, `ExitStatus`, `Pipe` (§6) |
| `os.clock` | `clock/clock.mt` | the monotonic and realtime clocks, `Instant`, `sleep`, `cpu_time` (§6) |
| `os.env` | `env/env.mt` | the arguments and the environment (§6) |
| `os.stdio` | `stdio/stdio.mt` | stdout, stderr, stdin (§6) |

A module directory's `NAME.macos.mt`, `NAME.linux.mt` and `NAME.host.mt`
are the host family's files (docs/manifest.md §19, docs/host.md §14):
for a host whose OS is macOS, `NAME.macos.mt` is loaded in place of a
`NAME.host.mt` or `NAME.mt` beside it, else `NAME.host.mt`, else
`NAME.mt`; a file of another stem in the directory is loaded for every
host. So `os.sys` is `path.mt` everywhere and one `sys.OS.mt` per OS, and
`os.file` is `file.mt` on macOS and `file.linux.mt` on Linux.

Every module costs nothing when unused: a program that uses none of them
loads none, and one that uses `os.clock` alone links `clock_gettime` and
nothing else.

## 2. `os.sys`: the boundary in one set of names

`os.sys` is the only module of std.os that names the manifest's
wrappers. Its names, one file per operating system:

- **constants**: `O_RDONLY`, `O_WRONLY`, `O_RDWR`, `O_CREAT`, `O_TRUNC`,
  `O_APPEND`, `O_NONBLOCK`, `O_CLOEXEC`; `EINTR`, `EBADF`, `EAGAIN`,
  `EMFILE`, `EPIPE`, `EINPROGRESS`, `ECONNRESET`, `ETIMEDOUT`;
  `CLOCK_MONOTONIC`, `CLOCK_REALTIME` — each OS's own values
  (macOS's `EAGAIN` is 35, Linux's 11; macOS's `CLOCK_MONOTONIC` 6,
  Linux's 1);
- **files**: `open(path: &u8, flags, mode) -> Result<Fd, Errno>`
  (close-on-exec, again on `EINTR`), `read`, `write`, `pread`, `close(fd:
  Fd)`, `fsync`, `unlink(path: &u8)`, `set_nonblocking`, `pipe(&mut [i32;
  2])` (both ends close-on-exec);
- **sockets** (IPv4 TCP): `sockaddr_in(ip, port, &mut [u8; 16])`,
  `sockaddr_port`, `sockaddr_ip` (macOS's `struct sockaddr_in` begins with
  its length, Linux's does not: the layout is the OS file's),
  `tcp_socket()` (close-on-exec, non-blocking, `SO_NOSIGPIPE` on macOS
  so a write to a closed peer is `EPIPE`, not a signal), `reuse_addr`,
  `bind`, `listen`, `accept` (the connection made close-on-exec and
  non-blocking), `connect`, `socket_error` (`SO_ERROR`: how a
  non-blocking connect ended), `local_addr`, `shutdown_write`;
- **processes**: `start_process(path: &u8, argv: usize, envp: usize,
  stdin: i32, stdout: i32) -> Result<i32, Errno>` (macOS:
  `posix_spawn` with file actions that `dup2` the given descriptors onto
  0 and 1), `waitpid(pid) -> Result<i32, Errno>` (the wait status, again
  on `EINTR`);
- **clocks**: `clock_ns(clock) -> u64`, `sleep_ns(ns)`, `cpu_time_us()`
  (`getrusage(RUSAGE_SELF)`: user plus system time);
- **paths** (`path.mt`, every OS): `CPath`, `cpath(path: &[u8]) ->
  Result<CPath, Errno>` — the bytes and a NUL, at most `PATH_MAX` (1024)
  with it; a longer path or one holding a NUL is `Err(EINVAL)` — and
  `first(&CPath) -> &u8`, the address the OS reads.

A path crosses as the reference to its first byte (`&u8`, one word at
the boundary, docs/host.md §9), so a Mote text (`&[u8]`, no NUL) is
copied into a `CPath` first. `open`'s mode and `fcntl`'s argument are
variadic C arguments, which Darwin passes on the stack: the manifest's
`VARIADIC` says so (docs/host.md §9), and without it a file `create`d
would get a mode of whatever was in a register.

The Linux file has, today, what the executor needs (`clock_ns`,
`sleep_ns`, `cpu_time_us`, `read`, `write` and the constants); the rest is
task 74's, and until it is written the modules above it are refused on
Linux (§7).

## 3. The wake source (`os.wake`)

When no task is ready, the host's full executor (docs/exec.md §16)
blocks in its wake source until a descriptor a task armed is ready or
the timer queue's next deadline comes; an idle program uses no CPU. The
wake source is a trait, so each OS (and task 75's io_uring after it)
gives one implementation and the executor is written once:

```
pub enum Interest { Read, Write }

pub trait WakeSource {
    fn open(&mut self) -> Result<(), Errno>
    fn arm(&mut self, fd: i32, interest: Interest, waker: u8) -> Result<(), Errno>
    fn disarm(&mut self, fd: i32)
    fn armed(&self) -> bool
    fn wait(&mut self, timeout_us: i64) -> u32
    fn wait_fd(&mut self, fd: i32, interest: Interest) -> Result<(), Errno>
}
```

- `open`: the source made (once; again does nothing).
- `arm(fd, interest, waker)`: one readiness of `fd` for `interest`
  notified; when it comes, `wait` gives the bit of `waker` (a ready bit
  of the full executor, docs/exec.md §14.3). The waker crosses the kernel
  in the event's user data, plus one (0: no waker). Arming a descriptor
  again before it fires replaces its waiter. At most `WAKE_MAX` (64)
  descriptors are armed at once; one more is `Err(EMFILE)`.
- `disarm(fd)`: `fd` is being closed; it is armed no more (the kernel
  drops a closed descriptor's registrations itself).
- `armed()`: whether anything is armed.
- `wait(timeout_us)`: blocks until an armed descriptor is ready or
  `timeout_us` passes (−1: no limit; a wait of more than a day ends after
  a day and the executor goes round again), and gives the ready bits of
  the wakers whose descriptors came; each of them is armed no more.
  `EINTR` gives none.
- `wait_fd(fd, interest)`: blocks until `fd` allows `interest`, where no
  executor runs.

Each OS's file of `os.wake` names its implementation `Source` and its
empty value `EMPTY`; `os.wake` keeps one, `static var SOURCE: Source`,
and calls it only through functions generic over `W: WakeSource`, so a
`Source` that lacks a method of the trait is a type error at those calls
(dispatch is static, docs/bytes.md §6.1).

### 3.1 What the executor and the descriptors' waits call

| function | caller | what |
|---|---|---|
| `wake.start()` | exec.full's `clock_start` | opens the source; a host that cannot open one cannot run the executor: one line on stderr and exit 71 |
| `wake.armed()` | exec.full's `idle` | whether a descriptor is armed |
| `wake.wait(t)` | exec.full's `idle` | `Source.wait(t)`, its bits into the ready mask (`event.wake_bits`) |
| `wake.arm(fd, interest)` | a descriptor's wait | with an executor, `Source.arm` with the waker of the task being polled (`event.current()`); without one (`.block()`, a plain `fn main`, a test), `Source.wait_fd` on the spot |
| `wake.disarm(fd)` | a handle's close | `Source.disarm` |
| `async wake.ready(fd, interest)` | `accept`, `connect`, `read`, `write` | `arm`, then (with an executor) `await event.pending()` |

**A descriptor's wait** is readiness, then the call: the task makes its
non-blocking call; on `EAGAIN` it awaits `wake.ready`, which arms the
descriptor with its waker and suspends; the readiness sets that bit, the
executor polls the task, and it makes its call again. A spurious poll (an
`event.wake()` wakes every task, docs/exec.md §14.3) finds `EAGAIN` again
and arms again. Task 75's io_uring futures submit the call instead and
complete with its result; the trait's `arm` and `wait` are what both
shapes share.

The two-waiters check (docs/exec.md §14.6) does not see these waits:
each descriptor is inside an affine handle, which one task holds, so two
tasks waiting for one descriptor would have to share a handle the type
system does not let them share.

### 3.2 macOS: kqueue (`os.kqueue`)

`Kqueue { kq, n, fds, filters }`: the kqueue's descriptor (−1 until
`open`), and the armed table, `(fd, filter)` pairs. `arm` adds a
one-shot `EVFILT_READ` or `EVFILT_WRITE` event (`EV_ADD | EV_ONESHOT |
EV_RECEIPT`, its `udata` the waker plus one) and reads its receipt back,
so a failed registration is its errno at once. `wait` is one `kevent`
with no changes and room for 16 events, its timeout the deadline's
`timespec`; each event leaves the table and sets its waker's bit.
`wait_fd` arms with no waker and waits for that event.

### 3.3 Linux: epoll (`os.epoll`)

`Epoll { ep, n, fds }`. `arm` registers the descriptor with
`EPOLLIN` or `EPOLLOUT`, and `EPOLLONESHOT`, its data `fd << 8 | waker +
1` (`EPOLL_CTL_ADD`, or `EPOLL_CTL_MOD` on `EEXIST`: a one-shot
registration stays in the set, disabled); a descriptor is one
registration, so arming it for reading and writing at once leaves the
later interest. `wait` is one `epoll_pwait` with room for 16 events, its
timeout in milliseconds rounded up (a deadline is never early, and up
to a millisecond late). Until task 74, a Linux program arms nothing (its
descriptors' modules are pending, §7), so epoll is the executor's sleep
with a timeout: `async fn main` and `hal.timer.after` run on
linux-aarch64. Task 75 puts io_uring before it, behind the same trait,
selected by the manifest's `wake`.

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
pub fn sync(f: &File) -> Result<(), Errno>
pub fn raw(f: &File) -> i32
pub fn of_fd(fd: Fd) -> File
pub fn close(f: File) -> Result<(), Errno>
pub fn remove(path: &[u8]) -> Result<(), Errno>
```

A `File` holds an affine `Fd`, so it is affine: `close` takes it by
value, and a second `close` of the same `File` — or a read after the
close — is the affine checker's error at compile time
(`test/os/err_double_close.mt`). `close` is the type's closer
(docs/async.md §7): a cancelled task that held a `File` closes it. Every
call is again on `EINTR`; reads and writes block the thread, since a
regular file is always ready (kqueue and epoll have nothing to wait for
on one).

## 5. `os.socket`, `os.socket.tcp`

```
pub struct SocketAddr { pub ip: [u8; 4], pub port: u16 }
pub fn localhost(port: u16) -> SocketAddr            // 127.0.0.1
pub fn any(port: u16) -> SocketAddr                  // 0.0.0.0
pub affine struct TcpListener { fd: Fd }
pub fn listen(addr: SocketAddr) -> Result<TcpListener, Errno>     // SO_REUSEADDR, backlog BACKLOG (128)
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
trait's: `ETIMEDOUT` is `Timeout`, any other error `Reset`. UDP is task
74's.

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
pub fn start(c: &Command) -> Result<Child, Errno>   // with this program's environment
pub affine struct Child { pid: i32 }
pub fn id(c: &Child) -> i32
pub fn wait(c: Child) -> Result<ExitStatus, Errno>  // blocks
pub struct ExitStatus { pub code: i32, pub signal: i32 }   // code -1 when a signal ended it
pub fn success(s: &ExitStatus) -> bool
pub affine struct Pipe { pub read: file.File, pub write: file.File }
pub fn pipe() -> Result<Pipe, Errno>
pub fn exit(status: i32) -> never                   // hal.host.exit
```

`start` builds the C argv (a NULL-terminated array of the strings'
addresses, `hal.host.addr`) and passes `envp` as the process got it
(`os.env.envp()`). A pipe's ends are close-on-exec, so the child keeps
only what `stdin`/`stdout` dup onto its 0 and 1. `wait` blocks the
thread; a wait in the wake source (`EVFILT_PROC`, a pidfd) is task 74's.

**Clocks.** `monotonic_ns()`, `monotonic_us()` (`CLOCK_MONOTONIC`, which
never goes back: the executor's clock, docs/exec.md §16), `realtime_ns()`
(the wall clock since 1970), `Instant` with `now()`, `elapsed(&i) ->
Duration` and `between(&a, &b)`, `sleep(d)` (the whole thread: a task
awaits `hal.timer.after` instead), and `cpu_time() -> Duration`, the
CPU time the process has used (what `test/os/idle.mt` measures the
executor's sleep with).

**Arguments and environment.** `count()`, `arg(i, &mut buf) ->
Option<usize>` (argument `i` copied into `buf`, cut to it: the bytes
copied; `arg_len(i)` its length), `get(name, &mut buf) -> Option<usize>`
(the variable's value, cut likewise; `None` when it is not set),
`envp()`. They read `hal.host.ARGS` and the strings where the OS put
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

## 7. Not yet, and on Linux

A module that is not written for an OS yet has, as its file for that OS,
only

```
pub const PENDING: Str = "WHY"
```

and its use is one error, at the `use`, giving WHY (`modules_require`,
`src/modreq.c`): `os.file cannot be used on linux_aarch64 yet: std.os's
files on Linux are Phase 4 task 74 (…)` (`test/os/err_linux_pending.mt`).
So `os.file`, `os.socket`, `os.socket.tcp` and `os.process` are refused
on Linux until task 74 replaces their `.linux.mt` files with nothing (the
module's own file then serves both) and writes `sys.linux.mt`'s names
over system calls; `os.clock`, `os.env`, `os.stdio` and `os.wake` work
on both hosts now.

What the plan's task 74 adds beside: `Dir`, `Mmap`, `Udp`, `Env` and
`Args` as types, signals through `#[isr(SIGINT)]`, a child's stderr, a
child's `wait` in the wake source. The hosted Linux HAL of task 80
(`std/hal/linux/`) was drafted against an earlier sketch of std.os
(`os.iouring`, `os_*` built-ins that were never lowered); it is to be
written again over this API.

## 8. Tests

- `test/os/proj/` (a project whose mote.toml names macos-aarch64; plain
  `mote test` builds its tests for the host and runs them natively): a
  file written, read back, read at an offset, appended to and removed; a
  missing file and a path holding a NUL; a pipe through a child process
  (`/bin/sh -c`) and its exit status, a child ended by a signal, a
  program that is not there; a TCP exchange over loopback within one
  test, under `.block()` (each wait on the spot), and a connection
  refused; the clocks' monotonicity, a sleep's time and CPU time, the
  wall clock. Its files are golden `mote check` cases too. (They are not
  in std/: `mote test std` runs every test directory of std/ for a part.)
- `test/os/run.sh` (`./test/run.sh`'s `os`): proj/'s tests against
  `proj.expected`, and programs run natively on macOS and, where
  `MOTE_CONTAINER` names a container, on linux-aarch64, each against
  `CASE.HOST.expected`: `echo.mt`, a TCP echo over loopback
  between two tasks of one program on the executor; `idle.mt`, a task
  asleep for a second in `hal.timer.after`, which must use under 20 ms of
  CPU time; `ticks.mt`, three tasks' deadlines in order; `sleep.mt`,
  `timer.after(d).block()` and `clock.sleep` in a plain `fn main`, asleep;
  `args.mt`,
  arguments and a variable through `mote run -- …`; `files.mt`, the file
  and the child process as one program. The skips are lines, never
  silent.
- `test/os/err_double_close.mt`: closing a `File` twice is an error;
  `test/os/err_linux_pending.mt`: `os.file` on linux-aarch64.
