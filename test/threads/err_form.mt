// mote: check --host macos-aarch64
// A #[thread] fn's form (docs/threads.md §1): no parameters, not generic,
// giving nothing (or never), or an i64 to thread.blocking.
use thread

// error@+1: a #[thread] fn takes no parameters: what it works on comes through qget (docs/threads.md §1)
#[thread] fn with_args(n: u32) {}

// error@+1: a #[thread] fn is not generic
#[thread] fn generic<T>() {}

// error@+1: a #[thread] fn gives nothing back (its end is the thread's), or an i64 to thread.blocking; not u32 (docs/threads.md §1)
#[thread] fn gives() -> u32 { 1 }

#[thread] fn blocks() -> i64 { 2 }

#[thread] fn forever() -> never { loop {} }

fn main() -> u8 { 0 }
