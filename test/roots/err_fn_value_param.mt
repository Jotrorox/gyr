// mote: check
// The function value arrives through a parameter: 'apply' gets the store
// of every candidate in its summary.
fn keep(dst: &mut ?&u8, src: &u8) { dst = Some(src) }
fn apply(f: fn(&mut ?&u8, &u8), d: &mut ?&u8, s: &u8) { f(d, s) }

fn main() -> u8 {
    var slot: ?&u8 = None
    {
        let y: u8 = 5
        // error@+1: the call of 'apply' stores a reference to local 'y' in local 'slot', which outlives it
        apply(keep, &mut slot, &y)
    }
    if let Some(r) = slot { r } else { 0 }
}
