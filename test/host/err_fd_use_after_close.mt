// mote: check --std ../../std --host linux-aarch64
// Fd is affine: closing a file descriptor consumes it so a second close fails.
use hal.host.{fd_from_raw}
use hal.hosts.linux_aarch64.{sys_close}

fn main() {
    let fd = fd_from_raw(3)
    let _ = sys_close(fd)
    let _ = sys_close(fd)
}
