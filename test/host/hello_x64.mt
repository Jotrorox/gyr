// mote: size --host linux-x86_64
// hello as a static ELF for Linux on x86-64 (docs/host.md §10, docs/x64.md).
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
