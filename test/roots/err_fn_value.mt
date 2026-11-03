// mote: check
// A call through a function value is a call of every function of that
// type the program uses as a value (docs/roots.md §4).
fn keep(dst: &mut ?&u8, src: &u8) { dst = Some(src) }

fn main() -> u8 {
    var slot: ?&u8 = None
    {
        let y: u8 = 5
        let k = keep
        // error@+1: the call of 'keep' stores a reference to local 'y' in local 'slot', which outlives it
        k(&mut slot, &y)
    }
    if let Some(r) = slot { r } else { 0 }
}
