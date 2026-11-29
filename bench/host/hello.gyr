// hello, world on a host (Phase 4 tasks 70 and 81, docs/host.md §10): the
// manifest's write, a system call on Linux and libSystem's on macOS.
// bench/size.sh measures it on every host into bench/sizes.md.
use hal.host.{fd_from_raw, fd_into_raw, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    let r = sys_write(&out, "hello, world\n")
    let _ = fd_into_raw(out)
    match r {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
}
