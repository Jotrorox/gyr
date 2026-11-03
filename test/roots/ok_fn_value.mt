// mote: check
// Same store through a function value, but 'y' outlives 'slot'.
fn keep(dst: &mut ?&u8, src: &u8) { dst = Some(src) }
fn drop_it(dst: &mut ?&u8, src: &u8) {}

fn main() -> u8 {
    let y: u8 = 5
    var slot: ?&u8 = None
    let k = keep
    k(&mut slot, &y)
    let d = drop_it
    d(&mut slot, &y)
    if let Some(r) = slot { r } else { 0 }
}
