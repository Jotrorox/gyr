// mote: ir --after lower --verify
// Unit quantities are integers in their base unit (Duration in ns,
// Frequency in Hz, Voltage in mV): a unit method on a literal is an
// immediate, on a value it is intrinsic unit.NAME. + and - on them are
// checked like integers. A Duration is 8 bytes of ns, so minutes and
// hours fit (a 4-byte Duration stopped at 4.29 s).
fn wait(d: Duration) -> Duration { d + 500.ms() }
fn longer(d: Duration, e: Duration) -> bool { d > e }
fn clock() -> Frequency { 8.mhz() }
fn supply() -> Voltage { 3.3.v() - 300.mv() }
fn ticks(n: u8) -> Duration { n.us() }
fn budget() -> Cycles { 40.cycles() }
fn configure(mode: u8, clock: Frequency) -> u8 { mode }
fn named() -> u8 { configure(clock = 4.mhz(), mode = 1) }
fn timeout() -> Duration { 5.min() + 1.h() }
// d.spin() busy-waits d: intrinsic spin, which the backend expands into a
// counted loop (docs/avr.md §6.8).
fn pause(d: Duration) { d.spin() }
fn settle() { 20.ms().spin() }
