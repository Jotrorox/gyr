// mote: check
// Only + and - with the same unit, and comparisons.
fn later(a: Duration, b: Duration) -> bool { a + b > 1.s() }
fn diff(a: Voltage, b: Voltage) -> Voltage { a - b }
fn ticks(n: u16) -> Duration { n.ms() }
