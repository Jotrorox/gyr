// mote: check --host linux-aarch64 --wake kqueue
// --wake names a wake source the host's manifest lists (docs/os.md §3.4):
// linux-aarch64's are io_uring and epoll, so kqueue is refused, naming
// them.
async fn main() {}
