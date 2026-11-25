// mote: ir --verify --host linux-aarch64
// A host manifest's system calls (docs/host.md §9, docs/ir.md §4): each
// sys_NAME is `intrinsic syscall.NAME(nr, …)`, the number from SYSCALLS,
// every argument an i64 word: a slice its address and length, a handle
// (&Fd, Fd, Prot, MapFlags) its field; a Result<T, Errno> is Err when the
// kernel gives -4095..-1, the errno its negation.
use hal.host.{fd_from_raw, PROT_READ, MapFlags, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    let n = match sys_write(&out, "hi\n") {
        Ok(n) => n as u8,
        Err(_) => 1,
    }
    let pid = sys_getpid()
    let m = sys_mmap(0, 4096, PROT_READ, MapFlags { bits: 0x22 }, -1, 0)
    let c = sys_close(out)
    match (m, c) {
        (Ok(_), Ok(_)) => n +% (pid as u8),
        _ => 2,
    }
}
