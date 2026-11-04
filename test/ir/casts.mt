// mote: ir --after lower --verify
// `as` is the only conversion: it widens, truncates and swaps byte order
// with one cast and never traps; .try_into() asks the backend whether the
// value fits (intrinsic fits) and builds an Option.
enum Mode { Off = 0, Slow = 3, Fast = 0x20 }
fn widen(x: u8) -> u32 { x as u32 }
fn narrow(x: u16) -> u8 { x as u8 }
fn signed(x: i8) -> i16 { x as i16 }
fn reinterpret(x: i8) -> u8 { x as u8 }
fn flag(b: bool) -> u8 { b as u8 }
fn code(m: Mode) -> u8 { m as u8 }
fn wire(x: u16be) -> u16 { x as u16 }
fn same(x: u8) -> u8 { x as u8 }
fn literal() -> u8 { 300 as u8 }
fn small(big: u16) -> u8 {
    let n: Option<u8> = big.try_into()
    n.unwrap_or(255)
}
