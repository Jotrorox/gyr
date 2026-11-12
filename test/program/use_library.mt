// mote: check --comptime
// The library is a module like any other: `program` is a keyword, but a
// use path may name std.program (docs/program.md §2), and its #[comptime]
// functions run in constants.
use std.program.{plus, times, UNBOUNDED}
use std.program as seq

const SUM: u32 = plus(UNBOUNDED - 1, 5)
const LOOP: u32 = plus(1, times(seq.plus(4, 1), 8))
