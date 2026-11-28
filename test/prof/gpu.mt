// mote: prof --gpu --host linux-x86_64 --samples gpu.samples -o /dev/stdout
// mote prof --gpu's report from frame lines (docs/gpu.md §7): the frame
// rate from the lines' clocks, the intervals (one over 1/60 s by more
// than a millisecond), the GPU time a frame, and each mark's time (its
// timestamp less the one before) by the name its stage line gave, a mark
// with no name as its number. --samples reads the lines of a run's stderr
// from a file, as the sampler's do (docs/prof.md §6); -o writes the frame
// log, here after the report on stdout.
fn main() -> u8 { 0 }
