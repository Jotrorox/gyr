// os.wake's source on Windows: an I/O completion port (os.iocp,
// docs/windows.md §5.2).

use os.iocp

pub type Source = iocp.Iocp

pub const EMPTY: Source = iocp.EMPTY
