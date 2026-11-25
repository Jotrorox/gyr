// mote: check --std ../../../../std --manifest
// Host target and Phase 4 configuration loaded from mote.toml.
use hal.host.{Errno, Fd, fd_from_raw, fd_raw}
use hal.hosts.macos_aarch64.{sys_close}

fn touch(fd: Fd) -> Result<u32, Errno> {
    let _ = fd_raw(&fd)
    sys_close(fd)
}

fn main() {
    let _ = touch(fd_from_raw(3))
}
