// mote: check
// T4: a static truncated anywhere may not have a reference into it kept in
// a static anywhere.
static var BUF: [u8; ..8] = []
static var KEEP: ?&u8 = None

fn keep() { KEEP = Some(&BUF[0]) }

fn shrink() {
    // error@+1: static 'BUF' is truncated here, but a reference into it is kept in static 'KEEP', which may still use it
    BUF.pop()
}
