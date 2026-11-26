// mote: check --host linux-aarch64
// Whether this process may make an io_uring (docs/os.md §3.4):
// test/uring/run.sh runs it where the io_uring leg runs (the container)
// before anything else, and fails with its line when it may not — the
// suite never falls back to epoll behind a seccomp profile's back.
use os.stdio
use os.uring
use std.fmt

fn main() -> u8 {
    match uring.probe() {
        Ok(_) => {
            stdio.out("io_uring: io_uring_setup made a ring\n")
            0
        }
        Err(e) => {
            var b: [u8; 64] = [0; 64]
            let n = fmt.write(&mut b, "io_uring: io_uring_setup failed with errno {}\n", e.code).unwrap()
            stdio.out(&b[0..n])
            1
        }
    }
}
