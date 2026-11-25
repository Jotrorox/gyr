// std.os: the operating system, to a hosted program (docs/os.md). Its
// modules, each costing nothing when a program does not use it:
//
//   os.file          File: open, create, read, write, read_at, close
//   os.socket        SocketAddr, TcpListener: listen, accept (async)
//   os.socket.tcp    TcpStream: connect, read, write (async), close;
//                    a std.stream.Stream
//   os.process       spawn with argv and the child's stdin and stdout, wait
//   os.clock         the monotonic and the realtime clock, Instant, sleep
//   os.env           the program's arguments and environment
//   os.stdio         stdout and stderr
//   os.wake          the executor's wake source (kqueue on macOS, epoll on
//                    Linux), and the waits a descriptor's readiness makes
//
// Every descriptor is an affine hal.host.Fd inside its handle, so a handle
// is closed at most once, and closing one twice is a compile-time error;
// every error is hal.host.Errno. The OS-specific half is os.sys, one file
// per operating system behind the same names (docs/os.md §2): macOS's over
// libSystem, Linux's over raw system calls (task 74).

use hal.host

pub type Errno = host.Errno
pub type Fd = host.Fd
