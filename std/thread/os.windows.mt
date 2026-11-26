// std.thread on Windows: not written (docs/threads.md §9): CreateThread
// comes with the Windows host's runtime (Phase 4 task 69).
pub const PENDING: Str = "std.thread on Windows is not written: its threads come with the PE32+ runtime of Phase 4 task 69 (docs/threads.md §9)"
