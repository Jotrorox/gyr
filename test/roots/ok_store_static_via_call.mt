// mote: check --roots
// The same function called with a static: accepted.
static var SLOT: ?&u8 = None
static VALUE: u8 = 3

fn keep(v: &u8) { SLOT = Some(v) }

fn main() { keep(&VALUE) }
