// mote: build --host linux-aarch64 --asm
// hello, world as a static ELF for Linux on AArch64 (docs/host.md §10): the
// listing of _start, which ends in exit_group with main's u8, and main, whose
// sys_write is the svc of the manifest's SYSCALLS entry (§9).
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
