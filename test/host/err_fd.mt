// mote: check --std ../../std --host linux-aarch64
// Passing a raw integer where affine Fd is required is a type error.
use hal.hosts.linux_aarch64.{sys_close}

fn main() {
    let _ = sys_close(3)
}
