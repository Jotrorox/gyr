// mote: check --host windows-x86_64
// std.os on Windows is not written (docs/os.md §7): os.sys's file for
// Windows holds only its PENDING reason, and a program that uses it gets
// that one error at the use, not a cascade of undefined names. (On Linux
// every module of std.os is written now, task 74.)
// error@+1: os.sys cannot be used on windows_x86_64 yet: std.os on Windows is not written: the PE32+ image is Phase 4 task 69, its std.os task 92 (docs/os.md §7)
use os.sys

fn main() -> u64 { sys.clock_ns(sys.CLOCK_MONOTONIC) }
