// mote: check
// to_bytes needs the wire layout: a struct of Mote's default layout has
// padding that depends on the target.
struct Plain { a: u8, b: u16 }

fn image(p: Plain) -> u8 {
    // error@+1: Plain has no byte image for to_bytes: struct Plain has padding; declare it wire
    let b = p.to_bytes()
    0
}
