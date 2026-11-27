// mote: prof --host linux-x86_64 --samples err_nobegin.mt
// A run whose image wrote no begin line ended before its samples were
// written (killed, or a fault): no table (docs/prof.md §3). This file is
// its own samples file, and it has no line of the profiler.
fn main() -> u8 { 0 }
