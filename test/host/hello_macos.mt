// mote: size --host macos-aarch64
// hello as a Mach-O executable (docs/host.md §10): at most 20 KB, the floor
// of 16 KB pages (Phase 4 task 81); write and __error reached through
// bound pointers in __DATA, the image signed ad hoc (task 82).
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
