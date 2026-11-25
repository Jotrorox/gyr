// mote: ir --host linux-aarch64
// A Str crosses the host boundary only once the manifest says how (it has
// no NUL terminator a path needs): sys_openat's path is refused at the
// lowering of the call (docs/host.md §9).
use hal.host.{fd_into_raw}

fn main() -> u8 {
    // error@+1: 'sys_openat' takes a Str, which does not cross the host boundary (an integer, a slice, a one-field struct or a reference does; a Str has no NUL terminator: docs/host.md §9)
    match sys_openat(-100, "/etc/hostname", 0, 0) {
        Ok(fd) => fd_into_raw(fd) as u8,
        Err(e) => e.code as u8,
    }
}
