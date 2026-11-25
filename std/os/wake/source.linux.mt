// os.wake's source on Linux: epoll (os.epoll, docs/os.md §3), until task
// 75's io_uring takes its place behind the same trait.

use os.epoll

pub type Source = epoll.Epoll

pub const EMPTY: Source = epoll.EMPTY
