// mote: check
// #[comptime] marks a function; nothing else runs.
#[comptime] // error@+0: #[comptime] belongs on a fn
struct S { x: u8 }
