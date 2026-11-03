// mote: check
// A constraint travels up a chain of calls: put stores v in h, so does
// relay, and main breaks it.
struct Holder { r: &u8, n: u8 }

fn put(h: &mut Holder, v: &u8) { h.r = v }
fn relay(h: &mut Holder, v: &u8) { put(h, v) }

fn main() -> u8 {
    let x: u8 = 0
    var h = Holder { r: &x, n: 0 }
    {
        let y: u8 = 1
        // error@+1: the call of 'relay' stores a reference to local 'y' in local 'h', which outlives it
        relay(&mut h, &y)
    }
    h.n
}
