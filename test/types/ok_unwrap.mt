// mote: check
// unwrap() and expect("why") on Option and Result give the payload, and
// trap on None or Err (docs/bytes.md §2); expect's message is a string
// literal.
fn half(x: u8) -> Option<u8> { if x % 2 == 0 { Some(x / 2) } else { None } }
fn parse(x: u8) -> Result<u8, bool> { if x < 10 { Ok(x) } else { Err(true) } }

fn main() -> u8 {
    let a: u8 = half(4).unwrap()
    let b: u8 = parse(3).expect("digit")
    let c: u8 = half(6).expect("even")
    let d: u8 = parse(5).unwrap()
    a +% b +% c +% d
}
