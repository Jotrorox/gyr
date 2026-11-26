// os.process: other programs (docs/os.md §6). start starts one with its
// argv (argument 0 is its path) and the program's environment, with the
// child's stdin and stdout this program's or a descriptor it gives (a
// pipe's end); wait waits for it to end. A Child is affine: it is waited
// for at most once.

use hal.host
use hal.host.Errno
use os.env
use os.file
use os.sys

// The most arguments, and the most bytes of all of them with their NULs.
pub const ARGV_MAX: usize = 32
pub const ARGV_BYTES: usize = 4096

pub affine struct Child {
    pid: i32,
}

// How a child ended: its exit code, or the signal that ended it (code -1).
pub struct ExitStatus {
    pub code: i32,
    pub signal: i32,
}

// It exited with status 0.
pub fn success(s: &ExitStatus) -> bool { s.code == 0 }

// A pipe: what is written to `write` is read from `read`.
pub affine struct Pipe {
    pub read: file.File,
    pub write: file.File,
}

pub fn pipe() -> Result<Pipe, Errno> {
    var fds: [i32; 2] = [0; 2]
    sys.pipe(&mut fds)?
    Ok(Pipe { read: file.of_fd(host.fd_from_raw(fds[0])), write: file.of_fd(host.fd_from_raw(fds[1])) })
}

// The child's process id.
pub fn id(c: &Child) -> i32 { c.pid }

// What to start: a program's path, its arguments, and the descriptors
// its stdin, stdout and stderr are (-1: this program's). The strings are copied
// in, each with the NUL the OS wants after it.
pub struct Command {
    bytes: [u8; 4096],
    len: usize,
    starts: [u16; 32],
    n: usize,
    stdin: i32,
    stdout: i32,
    stderr: i32,
    bad: i32,
}

// The program at path, argument 0 its path.
pub fn command(path: &[u8]) -> Command {
    var c = Command { bytes: [0; 4096], len: 0, starts: [0; 32], n: 0, stdin: -1, stdout: -1, stderr: -1, bad: 0 }
    arg(&mut c, path)
    c
}

// One more argument. Past ARGV_MAX arguments or ARGV_BYTES bytes, start
// gives Err(E2BIG); an argument holding a NUL, Err(EINVAL).
pub fn arg(c: &mut Command, a: &[u8]) {
    if c.n == ARGV_MAX || c.len + a.len() + 1 > ARGV_BYTES {
        c.bad = 7
        return
    }
    c.starts[c.n] = c.len as u16
    var i: usize = 0
    while i < a.len() {
        if a[i] == 0 {
            c.bad = 22
        }
        c.bytes[c.len] = a[i]
        c.len += 1
        i += 1
    }
    c.bytes[c.len] = 0
    c.len += 1
    c.n += 1
}

// The child's stdin is f (a pipe's read end, a file).
pub fn stdin(c: &mut Command, f: &file.File) { c.stdin = file.raw(f) }

// The child's stdout is f (a pipe's write end, a file).
pub fn stdout(c: &mut Command, f: &file.File) { c.stdout = file.raw(f) }

// The child's stderr is f (a pipe's write end, a file).
pub fn stderr(c: &mut Command, f: &file.File) { c.stderr = file.raw(f) }

// Starts the command, with this program's environment.
pub fn start(c: &Command) -> Result<Child, Errno> {
    if c.bad != 0 {
        return Err(Errno { code: c.bad })
    }
    var ptrs: [usize; 33] = [0; 33]
    var k: usize = 0
    while k < c.n {
        let at = c.starts[k] as usize
        ptrs[k] = host.addr(&c.bytes[at..c.len])
        k += 1
    }
    let pid = sys.start_process(&c.bytes[0], host.addr_of(&ptrs), env.envp(), c.stdin, c.stdout, c.stderr)?
    Ok(Child { pid: pid })
}

// Waits for the child to end.
pub fn wait(c: Child) -> Result<ExitStatus, Errno> {
    let Child { pid } = c
    let st = sys.waitpid(pid)?
    if st & 0x7F == 0 {
        Ok(ExitStatus { code: (st >> 8) & 0xFF, signal: 0 })
    } else {
        Ok(ExitStatus { code: -1, signal: st & 0x7F })
    }
}

// The process ends with status, the other tasks with it.
pub fn exit(status: i32) -> never { host.exit(status) }

// This process's CPU time, user and system, as the kernel's accounting
// counts it, in µs: on Linux utime + stime of /proc/self/stat (whole
// ticks of 10 ms), on macOS getrusage's (docs/os.md §6).
pub fn cpu_us() -> u64 { sys.stat_cpu_us() }

// This process's resident set in KB: on Linux VmRSS of /proc/self/status
// (now), on macOS getrusage's ru_maxrss (the peak).
pub fn resident_kb() -> u64 { sys.resident_kb() }
