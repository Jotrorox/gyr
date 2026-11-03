// mote: check
// Nothing needs declaring before use.
fn f() -> u16 { g() as u16 + LIMIT }
const LIMIT: u16 = 10
fn g() -> u8 { DEFAULT.n }
const DEFAULT: Cfg = Cfg { n: 3 }
struct Cfg { n: u8 }
