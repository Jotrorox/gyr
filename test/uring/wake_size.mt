// mote: size --host linux-aarch64 --wake epoll
// mote size says which wake source the executor sleeps in (docs/os.md
// §3.4): here the fallback, epoll, chosen by --wake; without it the host
// manifest's first, io_uring (test/uring/echo).
use hal.timer

async fn main() {
    await timer.after(1.ms())
}
