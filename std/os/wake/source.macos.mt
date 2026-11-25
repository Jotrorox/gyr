// os.wake's source on macOS: kqueue (os.kqueue, docs/os.md §3).

use os.kqueue

pub type Source = kqueue.Kqueue

pub const EMPTY: Source = kqueue.EMPTY
