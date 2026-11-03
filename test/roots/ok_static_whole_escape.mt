// mote: check
// A reference to the whole static array is not invalidated by a pop.
static var BUF: [u8; ..8] = []
static var KEEP: ?&[u8; ..8] = None

fn keep() { KEEP = Some(&BUF) }
fn shrink() { BUF.pop() }
