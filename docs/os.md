# std.os — the specification of `std/os/`

This file is the spec of `std.os`, the operating system to a hosted
program (Phase 4 task 81's first implementation, on macOS over the
manifest's libSystem imports; task 74's over Linux's raw system calls
behind the same names, with directories, maps, UDP, the wall clock and
signals on both), of its wake source, the trait the host's executor
sleeps in (docs/exec.md §16; task 75's io_uring goes behind the same
trait), and of std.net's handles on a host, which std.os's sockets
implement (§12). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

What std.os rests on is the host's boundary (docs/host.md §9): the
manifest's `sys_*` wrappers, `hal.host`'s affine `Fd` and `Errno`, and
`hal.host`'s process built-ins (`exit`, `mem_u8`, `mem_word`, `addr`,
`addr_of`, `view`, `view_mut`, `ARGS`, `HANDLED`; docs/host.md §9.1).
Nothing in `src/` knows std.os: no `os_*` built-in exists, and every call
std.os makes is an import (an `IRI_IMPORT` on macOS) or a system call
(`IRI_SYSCALL` on Linux) of the manifest. What the compiler does for
std.os is general: a signal's handler is an `#[isr]` fn (§10, docs/host.md
§16), and a map's slice is rooted at its handle (§9, docs/roots.md §5).

## 1. Modules

| module | file(s) | what |
|---|---|---|
| `os` | `std/os/os.mt` | the list below; `Errno`, `Fd` |
| `os.sys` | `sys/path.mt`, `sys/sys.macos.mt`, `sys/sys.linux.mt` | the boundary std.os is written against (§2) |
| `os.wake` | `wake/wake.mt`, `wake/source.macos.mt`, `wake/source.linux.mt` | `WakeSource`, `Interest`, the executor's source, a descriptor's wait (§3) |
| `os.kqueue` | `kqueue/kqueue.mt` | macOS's source: kqueue (§3.2) |
| `os.epoll` | `epoll/epoll.mt` | Linux's source: epoll (§3.3) |
| `os.file` | `file/file.mt` | `File` (§4) |
| `os.dir` | `dir/dir.mt` | `Dir`, `Entry`, `Kind`; making and removing a directory (§4.1) |
| `os.mmap` | `mmap/mmap.mt` | `Mmap`: a file mapped, its bytes a `&mapped [u8]` (§9) |
| `os.socket` | `socket/socket.mt` | `SocketAddr`, `TcpListener` (§5) |
| `os.socket.tcp` | `socket/tcp/tcp.mt` | `TcpStream`, a `std.stream.Stream` (§5) |
| `os.socket.udp` | `socket/udp/udp.mt` | `Udp`, `Received` (§5) |
| `os.process` | `process/process.mt` | `Command`, `Child`, `ExitStatus`, `Pipe` (§6) |
| `os.clock` | `clock/clock.mt` | the monotonic and realtime clocks, `Instant`, `sleep`, `cpu_time`, `WallTime` (§6) |
| `os.env` | `env/env.mt` | the arguments (`Args`) and the environment (§6) |
| `os.stdio` | `stdio/stdio.mt` | stdout, stderr, stdin (§6) |
| `os.signal` | `signal/signal.mt` | `raise`, `send`, `id`; the handlers are `#[isr(SIG)]` fns (§10) |

A module directory's `NAME.macos.mt`, `NAME.linux.mt` and `NAME.host.mt`
are the host family's files (docs/manifest.md §19, docs/host.md §14):
for a host whose OS is macOS, `NAME.macos.mt` is loaded in place of a
`NAME.host.mt` or `NAME.mt` beside it, else `NAME.host.mt`, else
`NAME.mt`; a file of another stem in the directory is loaded for every
host. So `os.sys` is `path.mt` everywhere and one `sys.OS.mt` per OS;
every other module is one file for every host, written against
`os.sys`'s names. (Both Linux hosts share `sys.linux.mt`: the x86-64
manifest declares the same wrappers over its own table, docs/host.md
§3.3.)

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

### 3.2a Signals and the sleep

A program that handles signals (§10) can be woken by one: its handler
sets a ready bit. Without care the executor would lose that wake if the
signal came after its test of the ready mask and before its wait. On a
host whose program handles signals, `hal.cpu.cli()` blocks the handled
signals and `sei()` lets them through (docs/host.md §16), so the
executor's test (`cli`, `take_ready`) runs with them blocked, and each
source lets them through for its wait alone:

- **kqueue**: `open` also registers each handled signal
  (`hal.host.HANDLED`) as an `EVFILT_SIGNAL` event; `wait` unblocks the
  handled signals, calls `kevent`, and blocks them again. A signal that
  came while they were blocked is delivered at the unblock (its handler
  runs) and its event is in the queue, so `kevent` returns at once; one
  during the call ends it (`EINTR`).
- **epoll**: `wait` passes `epoll_pwait` a signal mask with nothing
  blocked: a pending signal is delivered as the call starts, which it
  ends with `EINTR`.

The executor's end changes with it: with no ready task, no deadline and
nothing armed, a program that handles a signal sleeps (until one comes)
rather than exit (docs/exec.md §16). A source behind the trait that waits
some other way (task 75's io_uring: `io_uring_enter`'s signal mask) must
let the handled signals through for its wait in the same way.

### 3.3 Linux: epoll (`os.epoll`)

`Epoll { ep, n, fds }`. `arm` registers the descriptor with
`EPOLLIN` or `EPOLLOUT`, and `EPOLLONESHOT`, its data `fd << 8 | waker +
1` (`EPOLL_CTL_ADD`, or `EPOLL_CTL_MOD` on `EEXIST`: a one-shot
registration stays in the set, disabled); a descriptor is one
registration, so arming it for reading and writing at once leaves the
later interest. `wait` is one `epoll_pwait` with room for 16 events, its
timeout in milliseconds rounded up (a deadline is never early, and up
to a millisecond late). Task 75 puts io_uring before it, behind the same
trait, selected by the manifest's `wake`.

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
(`test/os/err_double_close.mt`). `close` is the type's closer
(docs/async.md §7): a cancelled task that held a `File` closes it. Every
call is again on `EINTR`; reads and writes block the thread, since a
regular file is always ready (kqueue and epoll have nothing to wait for
on one).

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
(`test/os/err_dir_twice.mt`). `remove` of a directory that holds an entry
is `Err(ENOTEMPTY)`.

## 5. `os.socket`, `os.socket.tcp`, `os.socket.udp`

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
```

`start` builds the C argv (a NULL-terminated array of the strings'
addresses, `hal.host.addr`) and passes `envp` as the process got it
(`os.env.envp()`). A pipe's ends are close-on-exec, so the child keeps
only what `stdin`/`stdout`/`stderr` put on its 0, 1 and 2. How the child
is started differs per OS (§8). `wait` blocks the thread (a wait in the
wake source, `EVFILT_PROC` or a pidfd, is not written: §7).

**Clocks.** `monotonic_ns()`, `monotonic_us()` (`CLOCK_MONOTONIC`, which
never goes back: the executor's clock, docs/exec.md §16), `realtime_ns()`
(the wall clock since 1970), `Instant` with `now()`, `elapsed(&i) ->
Duration` and `between(&a, &b)`, `sleep(d)` (the whole thread: a task
awaits `hal.timer.after` instead), and `cpu_time() -> Duration`, the
CPU time the process has used (what `test/os/idle.mt` measures the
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
names of `sys.linux.mt`); on Windows `os.sys` is pending (its image is
task 69's, its std.os task 92's): `os.sys cannot be used on
windows_x86_64 yet: …` (`test/os/err_windows_pending.mt`).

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
runs Mote code between the fork and the exec, which must not write the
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
  out of its block (S3) — `test/os/err_mmap_escape.mt`;
- `unmap` takes the `Mmap` by value, a move, and **a move of an affine
  local is a truncation point of it** (docs/roots.md §5): every
  interior reference rooted at it ends there, so a read through the slice
  after the unmap, of memory no longer mapped, is a compile-time error
  naming the move, not a fault at run time (`test/os/err_mmap_unmapped.mt`);
- an `Mmap` is affine: a second `unmap` is the affine checker's error
  (`test/os/err_mmap_twice.mt`), not a `munmap` of whatever is mapped
  there by then.

Any move of the `Mmap` ends its slices, not unmap's alone: bound to
another name (`let n = m`), assigned, put in a struct literal or passed
by value to any function, the map could be unmapped through the new
owner where root inference does not look, so the move is where the
slices of the old name end (`test/os/err_mmap_moved.mt`); the new owner's
`bytes` gives a slice of its own.

## 10. Signals: `#[isr(SIG)]` and `os.signal`

A host's vector table is its manifest's `SIGNALS` (docs/host.md §2, §16):
an `#[isr(SIGINT)]` fn is SIGINT's handler. `_start` installs every one
the program binds before main (rt_sigaction on Linux, sigaction on
macOS), with the handled signals blocked while one runs, so handlers do
not nest, as an MCU's ISRs do not. The front end holds a handler to the
ISR rules (docs/calls.md §2): it calls only `#[isr_safe]` functions, and
what it shares with the rest of the program is an `Atomic<T>` or a
`Critical<T>` (`test/os/err_signal_unsafe.mt`, `err_signal_static.mt`).
A name that is not in `SIGNALS` (`err_signal_unknown.mt`), one that is
not catchable, and two handlers of one signal (`err_signal_twice.mt`) are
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

- `test/os/proj/` (a project whose mote.toml names macos-aarch64; `mote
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
  Its files are golden `mote check` cases too. (They are not in std/:
  `mote test std` runs every test directory of std/ for a part.)
- `test/os/run.sh` (`./test/run.sh`'s `os`): on macos-aarch64 natively
  and on linux-aarch64 natively or in `MOTE_CONTAINER`, each program
  against `CASE.HOST.expected` — `echo.mt`, a TCP echo between two tasks
  on the executor; `idle.mt`, a task asleep for a second in
  `hal.timer.after` under 20 ms of CPU time; `ticks.mt`, three tasks'
  deadlines in order; `sleep.mt`, `.block()` and `clock.sleep` asleep;
  `args.mt`, arguments and a variable through `mote run -- …`;
  `files.mt`, a file sorted by a child; `mmap.mt`, a file written and
  read back through `Mmap`, read-only, copy-on-write and empty;
  `pipe.mt`, a pipe through a child process (its stdin, stdout and
  stderr pipes, its status); `dir.mt`, a directory listed and removed;
  `udp.mt`, a UDP echo between two tasks; `netudp.mt`, std.net's `Udp`
  on the host; `wall.mt`, the calendar; `sigint.mt`, a SIGINT the
  program sends itself, handled by its `#[isr(SIGINT)]` fn, with a
  `Critical` shared with main; `sigexec.mt`, a SIGINT from a child
  waking a task while the executor sleeps; `sigterm.mt`, two handlers and
  two signals, the executor asleep between; `http/http.mt`, the Phase 3
  web server (§12) answering a client task over a real socket — then
  proj/'s tests against `proj.HOST.expected`, and the web server's serve
  lines against test/http/gate/net.mt's. The skips are lines, never
  silent.
- The compile errors, golden `mote check` cases: `err_double_close.mt`
  (a `File` closed twice), `err_dir_twice.mt`, `err_wait_twice.mt`,
  `err_udp_twice.mt`, `err_mmap_twice.mt` (each handle affine),
  `err_mmap_unmapped.mt`, `err_mmap_moved.mt` and `err_mmap_escape.mt`
  (§9),
  `err_signal_unknown.mt`, `err_signal_twice.mt`,
  `err_signal_unsafe.mt`, `err_signal_static.mt` (§10),
  `err_windows_pending.mt` (§7).

## 12. std.net on a host: the Tier 3 implementation

std.net (docs/net.md) is Mote's own TCP/IP stack on a part; its handles
— `listen`, `accept`, `connect`, a `TcpStream`'s `read`, `write`,
`close`, `abort`, `net.udp`, `send_to`, `recv_from`, … — are the network
API a program is written against. On a host the same package has, as
host family files (`std/net/src/NAME.host.mt`, loaded for a host in
place of `NAME.mt`, docs/host.md §14), an implementation of those
handles over std.os's sockets: the stack's work (ARP, IPv4, TCP's state
machine, the DHCP client, the task that owns the device) is the OS's, so
`arp`, `ip`, `tcp` and `wire` have empty host files, `dhcp()` does
nothing and `up()` gives the host's address (127.0.0.1 until
`set_addr`). The names and types are the stack's (docs/net.md §14), so a
program — std.http's keep-alive server among them, over `net.TcpStream`
— builds for a host unchanged: `test/os/http/http.mt` is
test/http/gate/net.mt's serve lines, compared line for line by run.sh,
answering a client task over the loopback interface on both hosts. What
the host implementation leaves out is what only a stack has: `input`,
`output`, `poll`, `service`, `run` (a host program has no device to give
the stack), `state`, `established`, `readable`, `writable`, `in_use`,
and the `try_connect` form; `abort` closes as `close` does.
