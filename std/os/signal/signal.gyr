// os.signal: signals (docs/os.md §10). A program handles one with an
// #[isr(SIG)] fn, SIG a name of the host manifest's SIGNALS (its vector
// table: SIGINT, SIGTERM, SIGCHLD, …): _start installs it as the signal's
// handler (rt_sigaction on Linux, sigaction on macOS) before main, and the
// ISR rules hold for it as for an interrupt handler (docs/calls.md §2): it
// calls only #[isr_safe] functions, and what it shares with the rest of
// the program is an Atomic<T> or a Critical<T>. Its usual work is a flag
// and `exec.event.wake()`, which makes a task waiting in the executor
// look at the flag: the executor's sleep is not lost to a signal that
// comes just before it (docs/os.md §10).
//
// This module sends signals: to this process (raise) or to another.

use hal.host.Errno
use os.sys

// This process's id.
pub fn id() -> i32 { sys.getpid() }

// Sends sig (the manifest's number: SIGINT, …) to this process. Its
// handler has run when raise returns: a signal a single-threaded process
// sends itself is delivered before kill(2) returns.
pub fn raise(sig: u8) -> Result<(), Errno> { sys.kill(sys.getpid(), sig) }

// Sends sig to the process pid.
pub fn send(pid: i32, sig: u8) -> Result<(), Errno> { sys.kill(pid, sig) }
