// os.wake's source on Linux (docs/os.md §3.3, §3.4): io_uring (os.uring),
// or its fallback epoll (os.epoll), as the program was built
// (os.wake.linux, hal.host.wake_ring).

use os.wake.linux

pub type Source = linux.Linux

pub const EMPTY: Source = linux.EMPTY
