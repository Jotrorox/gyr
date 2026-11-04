// mote: check --comptime
// unwrap() and expect("why") under comptime (docs/bytes.md §2): Some and
// Ok give their payload; None and Err are an error, and expect's message
// is printed (a part drops it).
fn half(x: u8) -> Option<u8> { if x % 2 == 0 { Some(x / 2) } else { None } }
fn parse(x: u8) -> Result<u8, bool> { if x < 10 { Ok(x) } else { Err(true) } }

const A: u8 = comptime half(8).unwrap()
const B: u8 = comptime parse(4).expect("digit")
// error@+1: unwrap found None
const C: u8 = comptime half(3).unwrap()
// error@+1: expect("digit") found Err
const D: u8 = comptime parse(12).expect("digit")
