// os.file on Linux: Phase 4 task 74 writes it over raw system calls,
// behind the names of file.mt (docs/os.md §7). Until then a program that
// uses it is refused, with this reason.
pub const PENDING: Str = "std.os's files on Linux are Phase 4 task 74 (raw system calls behind the names of the macOS implementation, docs/os.md §7)"
