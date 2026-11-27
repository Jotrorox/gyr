// mote: prof --host macos-aarch64 --source perf --samples lines.samples
// The perf source is Linux's perf_event_open: macOS has the timer source
// only (docs/prof.md §1, §2.2).
fn main() -> u8 { 0 }
