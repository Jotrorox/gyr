// mote: size --host linux-aarch64
// hello as a static ELF (docs/host.md §10): at most 1 KB (Phase 4 task 70),
// and with no static, one PT_LOAD (text and rodata) and PT_GNU_STACK: no
// data segment.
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
