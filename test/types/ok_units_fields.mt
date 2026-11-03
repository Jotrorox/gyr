// mote: check
// Units in structs, compared and passed on.
struct Cfg { period: Duration, clock: Frequency }
fn slow(c: Cfg) -> bool { c.period >= 1.s() && c.clock != 1.mhz() }
fn make() -> Cfg { Cfg { period: 10.ms(), clock: 8.mhz() } }
