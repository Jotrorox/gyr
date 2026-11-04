// mote: ir --after lower --verify
// o.unwrap() and r.expect("why") lower to a tag test whose failing arm is
// `trap unwrap` (docs/ir.md §7; the message is dropped); a Critical<T>'s
// get and set are atomic_load and atomic_store on the static's address,
// as an Atomic's load and store.
static level: Critical<u16> = Critical.new(500)

fn half(x: u8) -> Option<u8> { if x % 2 == 0 { Some(x / 2) } else { None } }
fn parse(x: u8) -> Result<u16, bool> { if x < 10 { Ok(x as u16) } else { Err(true) } }

fn main() -> u16 {
    let a = half(4).unwrap()
    level.set(parse(a).expect("digit"))
    level.get()
}
