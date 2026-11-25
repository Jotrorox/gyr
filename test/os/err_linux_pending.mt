// mote: check --host linux-aarch64
// std.os's files on Linux are task 74's (docs/os.md §7): os.file's file
// for Linux holds only its PENDING reason, and a program that uses it gets
// that one error at the use, not a cascade of undefined names.
// error@+1: os.file cannot be used on linux_aarch64 yet: std.os's files on Linux are Phase 4 task 74 (raw system calls behind the names of the macOS implementation, docs/os.md §7)
use os.file

fn main() {
    let f = file.create("/tmp/x").unwrap()
    let _ = file.close(f)
}
