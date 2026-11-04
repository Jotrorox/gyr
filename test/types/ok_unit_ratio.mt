// mote: check --comptime
// A ratio of two quantities of one unit is a plain number, rounded down,
// in the unit's representation (docs/exec.md §2): how many ticks of a
// timer a duration takes, how many cycles of a clock a second has.
const TICKS: u64 = 500.ms() / 16384.us()
const PER_SECOND: u32 = 8.mhz() / 1.hz()

fn ticks(d: Duration) -> u64 { d / 16384.us() + 1 }

fn main() { let n = ticks(20.ms()) }
