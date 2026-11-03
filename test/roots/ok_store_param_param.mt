// mote: check --roots
// S1 between two parameters becomes a constraint on every call: `v` must
// outlive `h`. Both calls here satisfy it.
struct Holder { r: &u8, n: u8 }

fn set(h: &mut Holder, v: &u8) { h.r = v }

static ANSWER: u8 = 42

fn main() -> u8 {
    let x: u8 = 1
    var h = Holder { r: &x, n: 0 }
    let y: u8 = 2
    set(&mut h, &y)
    set(&mut h, &ANSWER)
    h.n
}
